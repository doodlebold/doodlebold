#include "core/animation/AnimationVideo.h"

#include "core/animation/FrameStore.h"
#include "core/ffmpeg/ExternalProcess.h"
#include "core/io/DoodleFormat.h"
#include "core/raster/Channel.h"
#include "core/raster/TiledImage.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <future>
#include <numeric>
#include <optional>

namespace doodlebold {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("AnimationVideo", text);
}

// 0 for a rate that isn't a finite number: ffprobe's text is the file's, and "nan" or "inf" read as numbers.
double rateOf(const QString& fraction) {
    const QStringList parts = fraction.split(QLatin1Char('/'));
    const double num = parts.value(0).toDouble();
    const double den = parts.size() > 1 ? parts[1].toDouble() : 1.0;
    const double rate = den > 0 ? num / den : 0.0;
    return std::isfinite(rate) ? rate : 0.0;
}

QString number(double v) {
    return QString::number(v, 'f', 6);
}

constexpr int kExtractTimeoutMs = 30 * 60 * 1000;
// Pictures Add Video's estimate packs, spread over the video. One can be a fade or a title and pack far smaller than the rest;
// three, each on a thread of its own, take about the time of one.
constexpr int kCostSamples = 3;
// Tiles of each picture the estimate packs, spread over it: enough that three pictures' estimate came within 1.1 % of the real
// import on the research's 1080p clips, and few enough that the time doesn't grow much with the canvas (1.8 s at 1080p, 2.7 s on
// a 4K canvas).
constexpr int kCostTiles = 128;
// Bytes a pixel of an 8-bit RGBA picture takes.
constexpr int kRgbaBytes = 4;
// ms: FFmpeg seeking to one picture and writing it, in a 1080p video well under a second.
constexpr int kSampleTimeoutMs = 30 * 1000;

}

Result<VideoInfo, QString> probeVideo(const FfmpegTools& tools, const QString& file) {
    using R = Result<VideoInfo, QString>;
    const ProcessOutput out =
        runProcess(tools.ffprobe,
                   QStringList{QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-print_format"), QStringLiteral("json"),
                               QStringLiteral("-show_streams"), QStringLiteral("-show_format")} +
                       inputArguments(mediaUrl(file), ffmpeg_input::kVideoFormats),
                   FfmpegLocator::kTimeoutMs * 2);
    if (!out.succeeded())
        return R::failure(tr("The file could not be read as a video."));
    const QJsonObject root = QJsonDocument::fromJson(out.out).object();
    VideoInfo info;
    for (const auto& v : root.value(QStringLiteral("streams")).toArray()) {
        const QJsonObject s = v.toObject();
        const QString type = s.value(QStringLiteral("codec_type")).toString();
        if (type == QLatin1String("audio"))
            info.hasSound = true;
        if (type != QLatin1String("video") || info.size.isValid())
            continue;
        if (s.value(QStringLiteral("disposition")).toObject().value(QStringLiteral("attached_pic")).toInt() == 1)
            continue;  // a cover picture, not the video
        info.size = QSize(s.value(QStringLiteral("width")).toInt(), s.value(QStringLiteral("height")).toInt());
        info.fps = rateOf(s.value(QStringLiteral("avg_frame_rate")).toString());
        if (info.fps <= 0.0)
            info.fps = rateOf(s.value(QStringLiteral("r_frame_rate")).toString());
        info.seconds = s.value(QStringLiteral("duration")).toString().toDouble();
    }
    if (!info.size.isValid() || info.size.isEmpty())
        return R::failure(tr("The file has no video."));
    if (info.seconds <= 0.0)
        info.seconds = root.value(QStringLiteral("format")).toObject().value(QStringLiteral("duration")).toString().toDouble();
    if (!std::isfinite(info.seconds) || info.seconds <= 0.0)
        return R::failure(tr("The video's length could not be read."));
    return info;
}

QSize fittedSize(const QSize& source, const QSize& box) {
    if (source.isEmpty() || box.isEmpty())
        return {};
    QSize s = source.scaled(box, Qt::KeepAspectRatio);
    return s.expandedTo(QSize(1, 1));
}

VideoFrames::VideoFrames(VideoReference video, QSize canvas, QString cacheRoot)
    : m_video(std::move(video)), m_canvas(canvas), m_root(std::move(cacheRoot)) {}

QString VideoFrames::defaultCacheRoot() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)).filePath(QStringLiteral("video-frames"));
}

QString VideoFrames::folder() const {
    const QFileInfo file(m_video.path);
    QCryptographicHash hash(QCryptographicHash::Sha1);
    hash.addData(file.absoluteFilePath().toUtf8());
    hash.addData(QByteArray::number(file.lastModified().toMSecsSinceEpoch()));
    hash.addData(QByteArray::number(file.size()));
    hash.addData(number(m_video.fps).toUtf8());
    hash.addData(QByteArray::number(m_video.step) + '/' + QByteArray::number(m_video.scale));
    hash.addData(QByteArray::number(m_canvas.width()) + 'x' + QByteArray::number(m_canvas.height()));
    hash.addData(m_video.lossless ? "png" : "jpg");
    if (m_video.spliced)  // another part's pictures are other pictures; the whole file's folder keeps its name
        hash.addData((number(m_video.start) + QLatin1Char('+') + number(m_video.seconds)).toUtf8());
    return QDir(m_root).filePath(QString::fromLatin1(hash.result().toHex().left(20)));
}

QString VideoFrames::picturePath(int index) const {
    return QDir(folder()).filePath(QStringLiteral("%1.%2")
                                       .arg(index + 1, 6, 10, QLatin1Char('0'))
                                       .arg(m_video.lossless ? QStringLiteral("png") : QStringLiteral("jpg")));
}

bool VideoFrames::isCached() const {
    return QFileInfo::exists(QDir(folder()).filePath(QStringLiteral("complete")));
}

QSize pictureSize(const VideoReference& video, const QSize& canvas) {
    const QSize fit = fittedSize(video.sourceSize, canvas);
    if (video.scale == VideoReference::kFullScale)
        return fit;
    const auto scaled = [&](int side) {
        return std::max(1, int(std::lround(double(side) * video.scale / VideoReference::kFullScale)));
    };
    return QSize(scaled(fit.width()), scaled(fit.height()));
}

// FFmpeg's filter that reads the pictures at `fps`, or every step-th of them. FFmpeg's own fps filter at fps / step would drop the
// last picture at some lengths (8 of 2.1 s at 12 / 3, where 25 beats need 9), so every step-th of the pictures at `fps` is taken
// and timed again at fps / step, which the image files are written at with none repeated.
QString rateFilter(const VideoReference& video) {
    if (video.step == 1)
        return QStringLiteral("fps=%1").arg(number(video.fps));
    const QString picked = QStringLiteral("%1/%2").arg(number(video.fps)).arg(video.step);
    return QStringLiteral("fps=%1,select='not(mod(n\\,%2))',setpts=N/(%3*TB),fps=%3").arg(number(video.fps)).arg(video.step).arg(picked);
}

// How the cache keeps pictures: JPEG at FFmpeg's quality 3, or PNG for "Lossless" (no arguments).
QStringList cacheQualityArguments(const VideoReference& video) {
    return video.lossless ? QStringList() : QStringList{QStringLiteral("-q:v"), QStringLiteral("3")};
}

QString scaleFilter(const QSize& size) {
    return QStringLiteral("scale=%1:%2:flags=bicubic").arg(size.width()).arg(size.height());
}

// FFmpeg's input options that read only a spliced video's part: seeking to its start (as an input option, FFmpeg decodes from the
// key picture before and drops what is before the start, so the first picture is the one at the start) and reading its length.
// Before "-i". None for the whole file.
QStringList spliceArguments(const VideoReference& video) {
    if (!video.spliced)
        return {};
    return {QStringLiteral("-ss"), number(video.start), QStringLiteral("-t"), number(video.seconds)};
}

QStringList videoExtractArguments(const VideoReference& video, const QSize& box, const QString& folder) {
    const QSize fit = pictureSize(video, box);
    QStringList args = {QStringLiteral("-hide_banner"),
                        QStringLiteral("-v"),
                        QStringLiteral("error"),
                        QStringLiteral("-y"),
                        QStringLiteral("-nostdin"),
                        QStringLiteral("-progress"),
                        QStringLiteral("pipe:1")};
    args << spliceArguments(video);
    args << inputArguments(mediaUrl(video.path), ffmpeg_input::kVideoFormats);
    args << QStringList{QStringLiteral("-an"), QStringLiteral("-vf"), QStringLiteral("%1,%2").arg(rateFilter(video), scaleFilter(fit))};
    args << cacheQualityArguments(video);
    // A part writes the pictures it counts and no more. FFmpeg's rate filter rounds the part's length to a beat in its own way: one
    // picture more than the whole beats counted for many parts (14 for 1.13 s at 12 fps from 0.37 s; 11 for 0.9 s), and 13 or 14
    // for one length as its start moves.
    if (video.spliced)
        args << QStringLiteral("-frames:v") << QString::number(video.pictureCount());
    args << QStringLiteral("-start_number") << QStringLiteral("1")
         << mediaUrl(QDir(folder).filePath(video.lossless ? QStringLiteral("%06d.png") : QStringLiteral("%06d.jpg")));
    return args;
}

Result<int, QString> VideoFrames::extract(const FfmpegTools& tools, const VideoProgress& progress) const {
    using R = Result<int, QString>;
    const QString dir = folder();
    if (!QDir().mkpath(dir))
        return R::failure(tr("The folder for the video's pictures could not be made: %1").arg(dir));
    QProcess process;
    process.setProgram(tools.ffmpeg);
    process.setArguments(videoExtractArguments(m_video, m_canvas, dir));
    process.start(QIODevice::ReadOnly);
    if (!process.waitForStarted(FfmpegLocator::kTimeoutMs))
        return R::failure(tr("FFmpeg could not be started."));
    const int total = m_video.pictureCount();
    QByteArray pending;
    int done = 0;
    QElapsedTimer clock;
    clock.start();
    while (process.state() != QProcess::NotRunning) {
        process.waitForReadyRead(100);
        pending += process.readAllStandardOutput();
        int nl;
        while ((nl = static_cast<int>(pending.indexOf('\n'))) >= 0) {
            const QByteArray line = pending.left(nl).trimmed();
            pending.remove(0, nl + 1);
            if (line.startsWith("frame="))
                done = line.mid(6).toInt();
        }
        const bool cancelled = progress && !progress(std::min(done, total), total);
        if (cancelled || clock.elapsed() > kExtractTimeoutMs) {
            process.kill();
            process.waitForFinished(2000);
            QDir(dir).removeRecursively();
            return R::failure(cancelled ? QString() : tr("Reading it took too long."));
        }
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        const QString err = QString::fromUtf8(process.readAllStandardError()).trimmed();
        QDir(dir).removeRecursively();
        return R::failure(err.isEmpty() ? tr("FFmpeg could not read the video.") : err.section(QLatin1Char('\n'), -3));
    }
    QFile mark(QDir(dir).filePath(QStringLiteral("complete")));
    if (mark.open(QIODevice::WriteOnly))
        mark.write(QByteArray::number(total));
    return total;
}

QImage VideoFrames::picture(int index) {
    if (index < 0)
        return {};
    for (auto it = m_recent.begin(); it != m_recent.end(); ++it)
        if (it->first == index) {
            m_recent.splice(m_recent.begin(), m_recent, it);
            return it->second;
        }
    QImage fitted(picturePath(index));
    if (fitted.isNull())
        return {};
    const QImage out = pictureOnCanvas(fitted, m_canvas);
    m_recent.emplace_front(index, out);
    if (m_recent.size() > std::size_t(kMemoryPictures))
        m_recent.pop_back();
    return out;
}

QImage pictureOnCanvas(const QImage& picture, const QSize& canvas) {
    QImage out(canvas, QImage::Format_RGBA8888_Premultiplied);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const QSize fit = fittedSize(picture.size(), canvas);
    p.drawImage(QRect(QPoint((canvas.width() - fit.width()) / 2, (canvas.height() - fit.height()) / 2), fit), picture);
    return out;
}

namespace {

// The video's picture `seconds` in at each of `scales`, as Add Video's cache would hold it: at pictureSize, as JPEG (".jpg") and
// as PNG (".png"), in `folder`, named by the scale; one FFmpeg call, as each seeks and decodes. The cache's own pictures are what
// the frames are made of, and at a smaller size the JPEG's smoothing takes most of a grainy video's grain, so a picture read any
// other way packs differently (shrunk by Qt from a lossless full-size picture, the camera clip's at 50 % packed to nearly twice
// what its frames took). False if FFmpeg failed.
bool writeCachedPictures(const FfmpegTools& tools, const VideoReference& video, double seconds, const QSize& canvas,
                         const std::vector<int>& scales, const QString& folder) {
    QStringList graph;
    QStringList outputs;
    const int split = int(scales.size()) * 2;  // each scale as JPEG and as PNG
    graph << QStringLiteral("[0:v]split=%1").arg(split);
    for (int i = 0; i < split; ++i)
        graph.last() += QStringLiteral("[s%1]").arg(i);
    for (std::size_t k = 0; k < scales.size(); ++k) {
        VideoReference v = video;
        v.scale = scales[k];
        for (const bool lossless : {false, true}) {
            const int i = int(k) * 2 + (lossless ? 1 : 0);
            graph << QStringLiteral("[s%1]%2[o%1]").arg(i).arg(scaleFilter(pictureSize(v, canvas)));
            v.lossless = lossless;
            outputs << QStringLiteral("-map") << QStringLiteral("[o%1]").arg(i) << QStringLiteral("-frames:v") << QStringLiteral("1");
            outputs << cacheQualityArguments(v)
                    << mediaUrl(QDir(folder).filePath(QStringLiteral("%1.%2").arg(scales[k]).arg(lossless ? QLatin1String("png") : QLatin1String("jpg"))));
        }
    }
    QStringList args = {QStringLiteral("-hide_banner"), QStringLiteral("-v"),  QStringLiteral("error"), QStringLiteral("-y"),
                        QStringLiteral("-nostdin"),     QStringLiteral("-ss"), number(seconds)};
    args << inputArguments(mediaUrl(video.path), ffmpeg_input::kVideoFormats)
         << QStringList{QStringLiteral("-an"), QStringLiteral("-filter_complex"), graph.join(QLatin1Char(';'))};
    return runProcess(tools.ffmpeg, args + outputs, kSampleTimeoutMs).succeeded();
}

// The canvas's tile (tx, ty) as writeImage makes it of `canvas` (8-bit premultiplied RGBA), 0 past its edges.
Tile tileOf(const QImage& canvas, int tx, int ty) {
    Tile tile;
    tile.px.fill(0);
    const QRect area = QRect(tx * Tile::kSize, ty * Tile::kSize, Tile::kSize, Tile::kSize).intersected(canvas.rect());
    for (int y = area.top(); y <= area.bottom(); ++y) {
        const uchar* in = canvas.constScanLine(y) + std::size_t(area.left()) * kRgbaBytes;
        Channel* out = tile.at(area.left() - tx * Tile::kSize, y - ty * Tile::kSize);
        for (int i = 0; i < area.width() * kRgbaBytes; ++i)
            out[i] = fromUnorm8(in[i]);
    }
    return tile;
}

// One picture's cost as a frame: on the canvas as the frame holds it, kCostTiles of its tiles spread over it packed as the store
// and a file pack them, and the sum scaled to all of them. A transparent tile (the bands round a picture of another shape) is
// left out of the layer, so it costs nothing.
FrameCost frameCostOf(const QImage& picture, const QSize& size) {
    const QImage canvas = pictureOnCanvas(picture, size);
    const int columns = (size.width() + Tile::kSize - 1) / Tile::kSize;
    const int tiles = columns * ((size.height() + Tile::kSize - 1) / Tile::kSize);
    const int packed = std::min(tiles, kCostTiles);
    FrameCost cost;
    for (int k = 0; k < packed; ++k) {
        const int t = int((k + 0.5) * tiles / packed);  // the middles of equal runs of the tiles, row by row
        const Tile tile = tileOf(canvas, t % columns, t / columns);
        if (std::ranges::all_of(tile.px, [](Channel v) { return v == 0; }))
            continue;
        cost.storeBytes += double(FrameStore::packedTileBytes(tile));
        cost.fileBytes += double(DoodleFormat::animationTileBytes(tile));
    }
    cost.storeBytes *= double(tiles) / packed;
    cost.fileBytes *= double(tiles) / packed;
    return cost;
}

// The costs of one sample, at each scale, JPEG and PNG (scale by scale, as writeCachedPictures names them); empty if it couldn't
// be read.
std::vector<FrameCost> sampleCosts(const FfmpegTools& tools, const VideoReference& video, double seconds, const QSize& canvas,
                                   const std::vector<int>& scales) {
    const QTemporaryDir folder;
    if (!folder.isValid() || !writeCachedPictures(tools, video, seconds, canvas, scales, folder.path()))
        return {};
    std::vector<FrameCost> costs;
    for (const int scale : scales)
        for (const char* suffix : {"jpg", "png"}) {
            const QImage picture(folder.filePath(QStringLiteral("%1.%2").arg(scale).arg(QLatin1String(suffix))));
            if (picture.isNull())
                return {};
            costs.push_back(frameCostOf(picture, canvas));
        }
    return costs;
}

}

FrameCost pictureFrameCost(const QImage& picture, const QSize& canvas) {
    return frameCostOf(picture, canvas);
}

Result<FrameCosts, QString> estimateFrameCosts(const FfmpegTools& tools, const VideoReference& video, const QSize& canvas,
                                               const std::vector<int>& scales) {
    using R = Result<FrameCosts, QString>;
    std::vector<std::future<std::vector<FrameCost>>> samples;  // each on a thread of its own
    for (int i = 0; i < kCostSamples; ++i) {
        const double seconds = video.seconds * (i + 0.5) / kCostSamples;  // the middles of equal parts of its length
        samples.push_back(std::async(std::launch::async, [&tools, &video, &canvas, &scales, seconds] {
            return sampleCosts(tools, video, seconds, canvas, scales);
        }));
    }
    std::vector<FrameCost> sum(scales.size() * 2);
    int read = 0;
    for (auto& sample : samples) {
        const std::vector<FrameCost> costs = sample.get();
        if (costs.empty())
            continue;
        ++read;
        for (std::size_t i = 0; i < costs.size(); ++i) {
            sum[i].storeBytes += costs[i].storeBytes;
            sum[i].fileBytes += costs[i].fileBytes;
        }
    }
    if (read == 0)
        return R::failure(tr("No picture of the video could be read."));
    FrameCosts mean;
    for (std::size_t i = 0; i < sum.size(); ++i) {
        const FrameCost c{sum[i].storeBytes / read, sum[i].fileBytes / read};
        (i % 2 == 0 ? mean.jpeg : mean.lossless).push_back(c);
    }
    return mean;
}

Result<QByteArray, QString> extractVideoSound(const FfmpegTools& tools, const VideoReference& video) {
    using R = Result<QByteArray, QString>;
    QTemporaryDir dir;
    if (!dir.isValid())
        return R::failure(tr("No temporary folder for the video's sound."));
    const QString wav = dir.filePath(QStringLiteral("sound.wav"));
    QStringList args = {QStringLiteral("-hide_banner"), QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y")};
    args << spliceArguments(video);
    args << inputArguments(mediaUrl(video.path), ffmpeg_input::kVideoFormats);
    args << QStringList{QStringLiteral("-vn"),   QStringLiteral("-ac"),  QStringLiteral("2"),         QStringLiteral("-ar"),
                        QStringLiteral("48000"), QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"), mediaUrl(wav)};
    const ProcessOutput out = runProcess(tools.ffmpeg, args, kExtractTimeoutMs);
    QFile f(wav);
    if (!out.succeeded() || !f.open(QIODevice::ReadOnly))
        return R::failure(tr("The video's sound could not be read."));
    return f.readAll();
}

quint8 SoundPeaks::loudest(double from, double to) const {
    const auto index = [](double t) { return static_cast<std::ptrdiff_t>(std::floor(t * kPerSecond)); };
    const std::ptrdiff_t first = std::max<std::ptrdiff_t>(0, index(from));
    const std::ptrdiff_t last = std::min<std::ptrdiff_t>(std::ssize(peaks) - 1, std::max(first, index(to)));
    quint8 out = 0;
    for (std::ptrdiff_t i = first; i <= last; ++i)
        out = std::max(out, peaks[static_cast<std::size_t>(i)]);
    return out;
}

SoundPeaks peaksOf(const QByteArray& samples, int rate) {
    SoundPeaks out;
    const auto* sample = reinterpret_cast<const qint16*>(samples.constData());
    const qsizetype count = samples.size() / 2;
    const qsizetype per = std::max<qsizetype>(1, rate / SoundPeaks::kPerSecond);
    for (qsizetype start = 0; start < count; start += per) {
        int loudest = 0;
        for (qsizetype i = start; i < std::min(count, start + per); ++i)
            loudest = std::max(loudest, std::abs(int(sample[i])));
        out.peaks.push_back(static_cast<quint8>(std::min(255, loudest * 255 / 32767)));
    }
    return out;
}

Result<std::shared_ptr<const DecodedSound>, QString> DecodedSound::decode(const FfmpegTools& tools, const QByteArray& data,
                                                                          double seconds) {
    using R = Result<std::shared_ptr<const DecodedSound>, QString>;
    std::shared_ptr<DecodedSound> sound(new DecodedSound);
    sound->m_dir = std::make_unique<QTemporaryDir>();
    const QString in = sound->m_dir->filePath(QStringLiteral("clip"));  // no suffix: FFmpeg finds the type among the sounds
    const QString raw = sound->m_dir->filePath(QStringLiteral("clip.pcm"));
    QFile f(in);
    if (!sound->m_dir->isValid() || !f.open(QIODevice::WriteOnly) || f.write(data) != data.size())
        return R::failure(tr("No temporary folder for the sound."));
    f.close();
    const double length = std::isfinite(seconds) && seconds > 0.0 ? std::min(seconds, kLongestSeconds) : kLongestSeconds;
    const ProcessOutput out = runProcess(
        tools.ffmpeg,
        QStringList{QStringLiteral("-hide_banner"), QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y")} +
            inputArguments(mediaUrl(in), ffmpeg_input::kSoundFormats) +
            QStringList{QStringLiteral("-vn"), QStringLiteral("-t"), number(length), QStringLiteral("-ac"), QString::number(kChannels),
                        QStringLiteral("-ar"), QString::number(kRate), QStringLiteral("-f"), QStringLiteral("s16le"), mediaUrl(raw)},
        kExtractTimeoutMs);
    QFile::remove(in);
    sound->m_file = std::make_unique<QFile>(raw);
    if (!out.succeeded() || !sound->m_file->open(QIODevice::ReadOnly))
        return R::failure(tr("The sound could not be read."));
    const qint64 size = sound->m_file->size();
    const uchar* bytes = size > 0 ? sound->m_file->map(0, size) : nullptr;
    if (size > 0 && !bytes)
        return R::failure(tr("The sound could not be read."));
    sound->take(bytes, size);
    return std::shared_ptr<const DecodedSound>(std::move(sound));
}

std::shared_ptr<const DecodedSound> DecodedSound::fromSamples(const QByteArray& samples) {
    std::shared_ptr<DecodedSound> sound(new DecodedSound);
    sound->m_held = samples;
    sound->take(reinterpret_cast<const uchar*>(sound->m_held.constData()), sound->m_held.size());
    return sound;
}

// Whole frames only: a stray byte or sample at the end is left out.
void DecodedSound::take(const uchar* bytes, qint64 size) {
    constexpr qint64 kFrameBytes = qint64(sizeof(qint16)) * kChannels;
    const qint64 frames = bytes ? size / kFrameBytes : 0;
    m_samples = std::span<const qint16>(reinterpret_cast<const qint16*>(bytes), std::size_t(frames * kChannels));
    m_peaks = peaksOf(QByteArray::fromRawData(reinterpret_cast<const char*>(bytes), frames * kFrameBytes), kRate * kChannels);
}

FrameRate frameRateOf(double fps) {
    // Rates like 23.976 as a fraction over 1000; whole rates over 1.
    if (std::abs(fps - std::round(fps)) < 1e-6)
        return {static_cast<int>(std::lround(fps)), 1};
    const int num = static_cast<int>(std::lround(fps * 1000.0));
    const int g = std::gcd(num, 1000);
    return {num / g, 1000 / g};
}

AnimationExportPlan planAnimationExport(const Animation& animation, const QSize& canvas) {
    AnimationExportPlan plan;
    plan.size = canvas;
    plan.rate = frameRateOf(animation.fps);
    // A beat that shows the same frames as the one before it reuses its picture.
    std::vector<int> shown, before;
    for (int beat = 0; beat < animation.totalBeats(); ++beat) {
        shown.clear();
        for (const AnimationTrack& t : animation.tracks)
            shown.push_back(t.hidden || !t.showsAt(beat) ? -1 : t.frameAtBeat(beat));
        plan.beats.push_back(beat > 0 && shown == before ? plan.beats.back() : beat);
        std::swap(shown, before);
    }
    return plan;
}

namespace {

// The part of a trimmed clip that plays, as the start of its filter chain; nothing for a clip that isn't trimmed.
QString trimFilter(const SoundClip& clip) {
    if ((clip.trimStart <= 0.0 && clip.trimEnd <= 0.0) || clip.seconds <= 0.0)
        return {};
    return QStringLiteral("atrim=start=%1:duration=%2,asetpts=PTS-STARTPTS,").arg(number(clip.trimStart)).arg(number(clip.playedSeconds()));
}

}

// A clip's volume as FFmpeg's filter, before its other filters; nothing at full volume, so an export without a volume set is
// made as before.
QString volumeFilter(double gain) {
    return gain >= 1.0 ? QString() : QStringLiteral("volume=%1,").arg(number(gain));
}

AudioPlan soundClipsPlan(const std::vector<SoundClip>& clips, const std::vector<double>& gains, double fps, double seconds,
                         const QString& folder) {
    AudioPlan plan;
    QStringList parts, labels;
    for (const SoundClip& clip : clips) {
        const std::size_t index = static_cast<std::size_t>(&clip - clips.data());
        const double gain = index < gains.size() ? gains[index] : 1.0;
        const double start = clip.startBeat / fps;
        if (!clip.data || clip.data->isEmpty() || clip.muted || start >= seconds)
            continue;
        // No suffix from the clip's name: FFmpeg finds the type among the sounds (ffmpeg_input::kSoundFormats).
        const QString path = QDir(folder).filePath(QStringLiteral("clip%1").arg(clip.id));
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly) || f.write(*clip.data) != clip.data->size())
            continue;
        f.close();
        plan.inputs << path;
        const int input = static_cast<int>(plan.inputs.size());  // input 0 is the picture
        const QString label = QStringLiteral("s%1").arg(input);
        const auto ms = std::llround(start * 1000.0);
        parts << QStringLiteral("[%1:a]%2aresample=48000,aformat=sample_fmts=fltp:channel_layouts=stereo,adelay=%3|%3[%4]")
                     .arg(input)
                     .arg(trimFilter(clip) + volumeFilter(gain))
                     .arg(ms)
                     .arg(label);
        labels << QStringLiteral("[%1]").arg(label);
    }
    if (plan.inputs.isEmpty())
        return plan;
    parts << QStringLiteral("%1amix=inputs=%2:duration=longest:normalize=0,apad=whole_dur=%3,atrim=end=%3[mix]")
                 .arg(labels.join(QString()))
                 .arg(labels.size())
                 .arg(number(seconds));
    plan.filterGraph = parts.join(QLatin1Char(';'));
    plan.output = QStringLiteral("mix");
    return plan;
}

AnimationExportResult exportAnimation(const FfmpegTools& tools, const AnimationExportPlan& plan, EncodeSettings settings,
                                      const AudioPlan& audio, const std::function<QImage(int frame)>& picture,
                                      const VideoProgress& progress) {
    AnimationExportResult result;
    settings.size = plan.size;
    settings.rate = plan.rate;
    settings.duration = plan.seconds();
    FrameEncoder encoder(tools);
    if (!encoder.start(settings, audio)) {
        result.error = encoder.errorText();
        return result;
    }
    const int total = static_cast<int>(plan.beats.size());
    int shownFrame = -1;
    QImage frame;
    for (int i = 0; i < total; ++i) {
        if (plan.beats[std::size_t(i)] != shownFrame) {
            shownFrame = plan.beats[std::size_t(i)];
            frame = picture(shownFrame).convertToFormat(QImage::Format_RGBA8888);
        }
        if (!encoder.write(frame)) {
            result.error = encoder.errorText();
            encoder.cancel();
            return result;
        }
        if (progress && !progress(i + 1, total)) {
            encoder.cancel();
            result.cancelled = true;
            return result;
        }
    }
    if (!encoder.finish()) {
        result.error = encoder.errorText();
        return result;
    }
    result.ok = true;
    return result;
}

}
