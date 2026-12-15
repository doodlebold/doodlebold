#pragma once

#include "core/ffmpeg/ExternalProcess.h"
#include "core/ffmpeg/Ffmpeg.h"
#include "core/util/AppIdentity.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSize>
#include <QStringList>

#include <optional>

namespace doodlebold::test {

inline const std::optional<FfmpegTools>& systemFfmpeg() {
    static const std::optional<FfmpegTools> tools = [] {
        // The PATH's FFmpeg is run only once the user says yes (FfmpegLocator::locate); the tests say yes for this machine's.
        const auto found = FfmpegLocator::locate({}, {}, FfmpegLocator::onPath());
        return found.ok() ? std::optional<FfmpegTools>(found.value()) : std::nullopt;
    }();
    return tools;
}

// For a test that has the program find FFmpeg itself (TimelapseController::tools): says yes, in the tests' own settings, to the
// FFmpeg on the PATH, as the user does once in the program's "Use FFmpeg from the PATH?" question, which otherwise waits for an
// answer no one gives offscreen. The key is TimelapseController's kFfmpegApprovedKey.
inline void approvePathFfmpegForTheProgram() {
    app_identity::settings().setValue(QStringLiteral("ffmpeg/approvedOnPath"), FfmpegLocator::onPath());
}

// What ffprobe says about a written file.
struct ProbedClip {
    QSize size;
    double fps = 0.0;
    double duration = 0.0;
    bool hasAudio = false;
};

inline std::optional<ProbedClip> probeClip(const FfmpegTools& tools, const QString& file) {
    const ProcessOutput out =
        runProcess(tools.ffprobe,
                   {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-print_format"), QStringLiteral("json"),
                    QStringLiteral("-show_streams"), QStringLiteral("-show_format"), mediaUrl(file)},
                   30000);
    if (!out.succeeded())
        return std::nullopt;
    const QJsonObject root = QJsonDocument::fromJson(out.out).object();
    ProbedClip clip;
    clip.duration = root.value(QStringLiteral("format")).toObject().value(QStringLiteral("duration")).toString().toDouble();
    for (const auto& v : root.value(QStringLiteral("streams")).toArray()) {
        const QJsonObject stream = v.toObject();
        if (stream.value(QStringLiteral("codec_type")).toString() == QLatin1String("audio")) {
            clip.hasAudio = true;
        } else if (stream.value(QStringLiteral("codec_type")).toString() == QLatin1String("video")) {
            clip.size = QSize(stream.value(QStringLiteral("width")).toInt(), stream.value(QStringLiteral("height")).toInt());
            const QStringList rate = stream.value(QStringLiteral("r_frame_rate")).toString().split(QLatin1Char('/'));
            if (rate.size() == 2 && rate[1].toDouble() > 0.0)
                clip.fps = rate[0].toDouble() / rate[1].toDouble();
        }
    }
    return clip;
}

// ms: FFmpeg making movingPatternVideo's clip, which takes a fraction of a second.
inline constexpr int kPatternVideoTimeoutMs = 30 * 1000;

// A 64 × 48 test pattern that changes every picture, 2.1 s at 30 fps, with a tone: 25 beats at 12 a second, the last one a part.
inline std::optional<QString> movingPatternVideo(const FfmpegTools& tools, const QString& folder) {
    const QString file = QDir(folder).filePath(QStringLiteral("pattern.mp4"));
    const ProcessOutput out = runProcess(
        tools.ffmpeg,
        {QStringLiteral("-hide_banner"), QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"), QStringLiteral("-f"),
         QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("testsrc2=s=64x48:rate=30"), QStringLiteral("-f"),
         QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("sine=frequency=440:sample_rate=48000"), QStringLiteral("-t"),
         QStringLiteral("2.1"), QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"), file},
        kPatternVideoTimeoutMs);
    return out.succeeded() ? std::optional(file) : std::nullopt;
}

}
