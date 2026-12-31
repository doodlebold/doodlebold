#include "core/animation/AnimationGif.h"

#include "core/ffmpeg/FfmpegOutput.h"
#include "core/io/FileError.h"
#include "core/io/FileLimits.h"
#include "core/io/PictureFormats.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QPainter>
#include <QProcess>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <optional>
#include <unordered_map>
#include <utility>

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
// Where in a beat a GIF's picture is taken from: its middle (gifBeatPictures).
constexpr double kBeatMiddle = 0.5;
// Pictures of a GIF its estimate reads, as Add Video's estimate reads of a video (kCostSamples there).
constexpr int kGifCostSamples = 3;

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

// The pictures written, found again by what their beats show, so a loop's are composed and written once however often it plays.
class WrittenPictures {
public:
    explicit WrittenPictures(const Animation& animation) : m_looks(animation) {}

    // The file of a beat that looks as `beat` does; none if it is new.
    std::optional<int> find(int beat) {
        m_glance = m_looks.glanceAt(beat);
        const auto [first, last] = m_written.equal_range(m_glance);
        const auto it = std::find_if(first, last, [&](const auto& w) { return m_looks.same(w.second.beat, beat); });
        return it == last ? std::nullopt : std::optional(it->second.file);
    }

    // `beat`, the one find() last looked for, has been written.
    void add(int beat, int file) {
        if (!m_looks.damaged(beat))
            m_written.emplace(m_glance, Written{beat, file});
    }

private:
    struct Written {
        int beat = 0;
        int file = 0;
    };
    BeatLooks m_looks;
    std::unordered_multimap<std::uint64_t, Written> m_written;  // by glance
    std::uint64_t m_glance = 0;
};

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
// its start isn't rounded to the image reader's own 1/25 s. `files` is the number in each picture's file name.
QString concatList(const GifExportPlan& plan, const std::vector<int>& files) {
    QString list = QStringLiteral("ffconcat version 1.0\n");
    for (std::size_t i = 0; i < plan.pictures.size(); ++i)
        list += QStringLiteral("file '%1'\noption framerate %2\nduration %3\n")
                    .arg(pictureName(files[i]))
                    .arg(kHundredthsPerSecond)
                    .arg(QString::number(double(plan.pictures[i].hundredths) / kHundredthsPerSecond, 'f', 2));
    return list;
}

// The concat list as FFmpeg's input. Its "option" lines are refused in the demuxer's safe mode, so it is off: the list is the
// program's own, naming only the numbered files beside it. No demuxer list: the pictures it names are read with the PNG ones,
// which a list would have to name too.
QStringList listInput(const QString& list) {
    return QStringList{QStringLiteral("-f"), QStringLiteral("concat"), QStringLiteral("-safe"), QStringLiteral("0")} +
           inputArguments(mediaUrl(list));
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
    args << inputArguments(mediaUrl(palette)) << QStringLiteral("-lavfi")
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

// ---- Composing a GIF's pictures as browsers show them. Qt's reader composes them itself, but fills an area disposed to the
// background, and what a partial first picture leaves, with the GIF's background colour unless its first picture has a clear
// colour; browsers show those areas clear. Its reader gives neither a picture's rectangle nor its disposal, so the file's blocks are walked
// here, as the GIF89a description lays them out, each picture is decoded alone by Qt (a GIF of just it), and they are composed here.

// The blocks a GIF is made of, by their first byte.
constexpr char kExtensionBlock = 0x21;
constexpr char kImageBlock = 0x2c;
constexpr char kTrailerBlock = 0x3b;
constexpr quint8 kGraphicControlLabel = 0xf9;  // an extension that sets the next picture's delay, clear colour and disposal
// The header (signature and version, 6 bytes) and the logical screen descriptor (7) before the global colour table.
constexpr qsizetype kHeadBytes = 13;
constexpr qsizetype kScreenFlagsAt = 10;
// A colour table's flag in its flags byte, and its size: 2^(bits + 1) colours of 3 bytes.
constexpr quint8 kColourTableFlag = 0x80;
constexpr quint8 kColourTableSizeBits = 0x07;
constexpr int kBytesPerColour = 3;
// An image descriptor: the separator, left, top, width and height (two bytes each), then its flags byte.
constexpr qsizetype kDescriptorBytes = 10;
constexpr qsizetype kDescriptorFlagsAt = 9;
// A graphic control extension's packed byte, after the introducer, label and block size: disposal is bits 2 … 4.
constexpr qsizetype kControlPackedAt = 3;
constexpr int kDisposalShift = 2;
constexpr quint8 kDisposalBits = 0x07;
constexpr int kRestoreBackground = 2;  // the picture's area is cleared after it shows
constexpr int kRestorePrevious = 3;    // the picture's area goes back to what it was before it

struct GifBlockPicture {
    QRect rect;
    int disposal = 0;
    QByteArray control;  // its graphic control extension, whole; empty if it has none
    QByteArray image;    // its image descriptor, local colour table and coded data
};
struct GifBlocks {
    QByteArray head;  // header, logical screen descriptor and global colour table
    std::vector<GifBlockPicture> pictures;
};

int u16At(const QByteArray& b, qsizetype at) {
    return int(quint8(b[at])) | int(quint8(b[at + 1])) << 8;
}

qsizetype colourTableBytes(quint8 flags) {
    return (flags & kColourTableFlag) ? qsizetype(kBytesPerColour) << ((flags & kColourTableSizeBits) + 1) : 0;
}

// Past the data sub-blocks starting at `at` (each a length byte and that many bytes, a 0 length ending them); -1 if the file ends
// first.
qsizetype pastSubBlocks(const QByteArray& b, qsizetype at) {
    while (at < b.size()) {
        const int length = quint8(b[at]);
        at += 1 + length;
        if (length == 0)
            return at <= b.size() ? at : -1;
    }
    return -1;
}

// The pictures' blocks, or none if the file isn't laid out as a GIF should be (then Qt's own composing is used).
std::optional<GifBlocks> gifBlocks(const QByteArray& b) {
    if (b.size() < kHeadBytes || !b.startsWith("GIF8"))
        return std::nullopt;
    const qsizetype headEnd = kHeadBytes + colourTableBytes(quint8(b[kScreenFlagsAt]));
    if (headEnd > b.size())
        return std::nullopt;
    GifBlocks blocks{b.left(headEnd), {}};
    QByteArray control;
    for (qsizetype at = headEnd; at < b.size();) {
        if (b[at] == kTrailerBlock)
            return blocks;
        if (b[at] == kExtensionBlock && at + 2 < b.size()) {
            const qsizetype end = pastSubBlocks(b, at + 2);
            if (end < 0)
                return std::nullopt;
            if (quint8(b[at + 1]) == kGraphicControlLabel)
                control = b.mid(at, end - at);
            at = end;
        } else if (b[at] == kImageBlock && at + kDescriptorBytes < b.size()) {
            const qsizetype data = at + kDescriptorBytes + colourTableBytes(quint8(b[at + kDescriptorFlagsAt]));
            const qsizetype end = data < b.size() ? pastSubBlocks(b, data + 1) : -1;  // past the LZW code size byte
            if (end < 0)
                return std::nullopt;
            GifBlockPicture p;
            p.rect = QRect(u16At(b, at + 1), u16At(b, at + 3), u16At(b, at + 5), u16At(b, at + 7));
            p.disposal = control.size() > kControlPackedAt ? (quint8(control[kControlPackedAt]) >> kDisposalShift) & kDisposalBits : 0;
            p.control = std::exchange(control, {});
            p.image = b.mid(at, end - at);
            blocks.pictures.push_back(std::move(p));
            at = end;
        } else {
            return std::nullopt;
        }
    }
    return blocks;  // no trailer: the pictures found, as readers show a cut-short GIF
}

// Points `reader` at `device` with the allow-list's GIF reader, the only one asked about the bytes (io::openAllowedPicture says
// why). False if they aren't a GIF.
bool openAsGif(QImageReader& reader, QIODevice& device) {
    return io::openAllowedPicture(reader, device) && reader.format() == kGifFormat;
}

// One picture's own pixels, its rectangle's worth: decoded by Qt from a GIF of only it. Its clear colour comes out clear.
QImage decodedAlone(const GifBlocks& blocks, const GifBlockPicture& p, const QRect& area) {
    QByteArray one = blocks.head + p.control + p.image;
    one.append(kTrailerBlock);
    QBuffer buffer(&one);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader;
    if (!openAsGif(reader, buffer))
        return {};
    const QImage picture = reader.read();
    return picture.isNull() ? picture : picture.copy(area).convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

// The pictures in order, each over what the ones before left, on a canvas that starts clear: as browsers compose a GIF.
class BrowserComposer {
public:
    BrowserComposer(GifBlocks blocks, const QSize& screen)
        : m_blocks(std::move(blocks)), m_canvas(screen, QImage::Format_ARGB32_Premultiplied) {
        m_canvas.fill(Qt::transparent);
    }
    int count() const { return static_cast<int>(m_blocks.pictures.size()); }

    QImage next() {
        if (m_next >= m_blocks.pictures.size())
            return {};
        const GifBlockPicture& p = m_blocks.pictures[m_next++];
        const QRect area = p.rect.intersected(m_canvas.rect());
        const QImage before = p.disposal == kRestorePrevious ? m_canvas.copy(area) : QImage();
        if (const QImage own = decodedAlone(m_blocks, p, area); !own.isNull()) {
            QPainter paint(&m_canvas);
            paint.drawImage(area.topLeft(), own);
        }
        const QImage shown = m_canvas.copy();
        QPainter dispose(&m_canvas);
        dispose.setCompositionMode(QPainter::CompositionMode_Source);
        if (p.disposal == kRestoreBackground)
            dispose.fillRect(area, Qt::transparent);
        else if (p.disposal == kRestorePrevious)
            dispose.drawImage(area.topLeft(), before);
        return shown;
    }

private:
    GifBlocks m_blocks;
    QImage m_canvas;
    std::size_t m_next = 0;
};

}

int GifInfo::totalMs() const {
    return std::accumulate(delaysMs.begin(), delaysMs.end(), 0);
}

double GifInfo::seconds() const {
    return totalMs() / kMsPerSecond;
}

int gifPictureCount(const QString& path) {
    QFile file(path);
    QImageReader reader;
    return file.open(QIODevice::ReadOnly) && openAsGif(reader, file) ? std::max(0, reader.imageCount()) : 0;
}

Result<GifInfo, QString> readGifInfo(const QString& path) {
    using R = Result<GifInfo, QString>;
    QFile file(path);
    QImageReader reader;
    if (!file.open(QIODevice::ReadOnly) || !openAsGif(reader, file))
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

std::vector<int> gifBeatPictures(const GifInfo& info, double fps) {
    VideoReference length;
    length.seconds = info.seconds();
    length.fps = fps;
    std::vector<int> out;
    double endMs = info.delaysMs.empty() ? 0.0 : info.delaysMs.front();
    int shown = 0;
    for (int beat = 0; beat < length.beatCount(); ++beat) {
        // The beat's middle, not its start: a GIF's delays are rounded to hundredths (an 8 fps GIF's second picture starts at 130 ms,
        // after its second beat at 125), and the middle takes the picture showing for most of the beat, as FFmpeg's rate filter
        // takes a video's nearest.
        const double middleMs = (beat + kBeatMiddle) * kMsPerSecond / fps;
        while (shown + 1 < info.pictureCount() && endMs <= middleMs) {
            ++shown;
            endMs += info.delaysMs[static_cast<std::size_t>(shown)];
        }
        out.push_back(shown);
    }
    return out;
}

int gifPicturesSkipped(const GifInfo& info, double fps) {
    std::vector<int> shown = gifBeatPictures(info, fps);
    shown.erase(std::unique(shown.begin(), shown.end()), shown.end());  // in order, so repeats are neighbours
    return info.pictureCount() - static_cast<int>(shown.size());
}

std::vector<GifFrame> gifFrames(const GifInfo& info, double fps) {
    std::vector<GifFrame> frames;
    for (const int picture : gifBeatPictures(info, fps)) {
        if (!frames.empty() && frames.back().picture == picture && frames.back().hold < AnimationFrame::kMaxHold)
            ++frames.back().hold;
        else
            frames.push_back({picture, 1});
    }
    return frames;
}

struct GifPictureReader::Reading {
    std::optional<BrowserComposer> composer;
    QFile file;  // before `qt`, which reads it, so that it outlives it
    QImageReader qt;
    int read = -1;  // the last picture read, kept in `last`
    QImage last;
};

GifPictureReader::GifPictureReader(const QString& path, const GifInfo& info) : m_reading(std::make_unique<Reading>()) {
    QFile bytes(path);
    std::optional<GifBlocks> blocks;
    if (bytes.open(QIODevice::ReadOnly))
        blocks = gifBlocks(bytes.readAll());
    if (blocks && static_cast<int>(blocks->pictures.size()) == info.pictureCount())
        m_reading->composer.emplace(std::move(*blocks), info.size);
    m_reading->file.setFileName(path);
    if (m_reading->file.open(QIODevice::ReadOnly))
        openAsGif(m_reading->qt, m_reading->file);  // not a GIF: the reader is left with no file, and reads no picture
}

GifPictureReader::~GifPictureReader() = default;

QImage GifPictureReader::picture(int index) {
    Reading& r = *m_reading;
    while (r.read < index) {
        r.last = r.composer ? r.composer->next() : r.qt.read();
        ++r.read;
        if (r.last.isNull())
            break;
    }
    return r.read == index ? r.last : QImage();
}

FrameCosts estimateGifFrameCosts(const QString& path, const GifInfo& info, const QSize& canvas, const std::vector<int>& scales) {
    FrameCosts costs;
    costs.jpeg.resize(scales.size());
    GifPictureReader reader(path, info);
    int read = 0;
    for (int i = 0; i < kGifCostSamples; ++i) {
        // The middles of equal parts of its pictures, as Add Video samples a video's length.
        const QImage picture = reader.picture(static_cast<int>((i + 0.5) * info.pictureCount() / kGifCostSamples));
        if (picture.isNull())
            continue;
        ++read;
        for (std::size_t k = 0; k < scales.size(); ++k) {
            VideoReference v;
            v.sourceSize = info.size;
            v.scale = scales[k];
            const FrameCost c = pictureFrameCost(picture.scaled(pictureSize(v, canvas), Qt::IgnoreAspectRatio, Qt::SmoothTransformation), canvas);
            costs.jpeg[k].storeBytes += c.storeBytes;
            costs.jpeg[k].fileBytes += c.fileBytes;
        }
    }
    for (FrameCost& c : costs.jpeg) {
        c.storeBytes /= std::max(read, 1);
        c.fileBytes /= std::max(read, 1);
    }
    costs.lossless = costs.jpeg;
    return costs;
}

GifExportPlan planGifExport(const Animation& animation, const QSize& canvas, const GifExportSettings& settings) {
    GifExportPlan plan;
    plan.animation = animation;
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
    WrittenPictures written(plan.animation);
    std::vector<int> files;  // each picture's
    for (int i = 0; i < pictures; ++i) {
        const int beat = plan.pictures[static_cast<std::size_t>(i)].beat;
        const std::optional<int> again = written.find(beat);
        files.push_back(again.value_or(i));
        if (again) {
            if (!keepGoing(i + 1)) {
                result.cancelled = true;
                return result;
            }
            continue;
        }
        QImage image = picture(beat);
        if (image.size() != plan.size)
            image = image.scaled(plan.size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        // Qt's default compression: on a 1920 × 1080 drawing, lighter compression saved only a third of its 40 ms and wrote 20
        // times the bytes.
        QImageWriter writer(dir.filePath(pictureName(i)), "png");
        if (!writer.write(image.convertToFormat(QImage::Format_RGBA8888))) {
            result.error = writer.errorString();
            return result;
        }
        written.add(beat, i);
        if (!keepGoing(i + 1)) {
            result.cancelled = true;
            return result;
        }
    }
    const QString list = dir.filePath(QStringLiteral("pictures.ffconcat"));
    const QString palette = dir.filePath(QStringLiteral("palette.png"));
    QFile listFile(list);
    if (!listFile.open(QIODevice::WriteOnly) || listFile.write(concatList(plan, files).toUtf8()) < 0) {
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
    FfmpegOutput gif(output);
    if (!gif.open(&result.error) || !run(gifArguments(list, palette, plan, settings, gif.path()), 2) || !gif.finish(&result.error))
        return result;
    keepGoing(total);
    result.ok = true;
    return result;
}

}
