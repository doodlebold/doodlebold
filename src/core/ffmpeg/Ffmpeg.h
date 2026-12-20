#pragma once

#include "core/util/Result.h"

#include <QString>
#include <QStringList>

namespace doodlebold {

// FFmpeg runs as a separate program: no library is linked, frames pass through pipes.
struct FfmpegTools {
    QString ffmpeg;
    QString ffprobe;
    QString version;
    QStringList encoders;

    bool isValid() const { return !ffmpeg.isEmpty() && !ffprobe.isEmpty(); }
    bool hasEncoder(const QString& name) const { return encoders.contains(name); }
};

enum class FfmpegError {
    NotFound,
    NotRunnable,
    NoProbe,
    NotApproved,  // found only on the PATH, which the user hasn't said may be used (FfmpegLocator::onPath)
};
QString describe(FfmpegError error);

// A local file as FFmpeg's input or output argument: "file:" and the absolute path, so a name that starts with "-" or looks
// like a protocol ("http:…") is still read as a plain file.
QString mediaUrl(const QString& localFile);

// What FFmpeg may read an input with. Every input goes through inputArguments, so none is read with FFmpeg's defaults, which
// follow a playlist (HLS) or a list (concat) to other files, and to other protocols.
namespace ffmpeg_input {
// The protocols: local files, and the pipes Doodlebold feeds it. What an input opens in turn (a playlist's entries, a list's
// files) is held to the same list.
inline constexpr char kProtocols[] = "file,pipe";
// The demuxers a video is read with (Add Video, and the video an older file names): the containers Add Video's file dialog lists
// (MP4, MOV and M4V are mov; MKV and WebM matroska; AVI; GIF, which earlier versions read with FFmpeg) and the other ordinary
// ones (MPEG transport and program streams, FLV, WMV's ASF, Ogg). Playlists, lists and image sequences are left out: they open
// other files.
inline constexpr char kVideoFormats[] = "mov,matroska,avi,gif,mpegts,mpeg,flv,asf,ogg";
// The demuxers a sound is read with (Add Sound, a sound clip, a timelapse's sound): the types Add Sound's file dialog lists (WAV;
// MP3; Ogg, which holds Vorbis and Opus; FLAC; M4A, which is mov; raw AAC), the other single-file sound types (Wave64, AIFF, CAF,
// WavPack), and the video containers (Matroska, AVI, WMV's ASF, MPEG streams, FLV), whose sound "All files" may have added to a
// clip before this list. Each was checked to decode from a file with no suffix. Playlists and lists are left out: they open
// other files.
inline constexpr char kSoundFormats[] = "wav,mp3,ogg,flac,mov,aac,w64,aiff,caf,wv,matroska,avi,asf,mpegts,mpeg,flv";
}
// FFmpeg's arguments for one input, "-i" last: read through ffmpeg_input::kProtocols only and, when `formats` is given, only
// by those demuxers. `url` is mediaUrl's or a pipe's ("pipe:0"); the input's own options (-f, -ss) go before these.
QStringList inputArguments(const QString& url, const char* formats = nullptr);

// Looked for in order: the configured path (Options), Doodlebold's tools folder, the PATH. The first place with an ffmpeg
// decides: if it is broken the error says so instead of silently using another. One found only on the PATH runs only once the
// user has said yes to that very file (`approvedOnPath`): any program first on the PATH would otherwise be run.
class FfmpegLocator {
public:
    static constexpr int kTimeoutMs = 8000;

    static QString defaultToolsFolder();
    static QString executableName(const QString& base);
    // The ffmpeg the PATH has, for the user to say yes to; empty if none.
    static QString onPath();

    static Result<FfmpegTools, FfmpegError> locate(const QString& configured, const QString& toolsFolder,
                                                   const QString& approvedOnPath = {});
    // ffprobe is taken from beside ffmpeg, and from the PATH only with `probeOnPath` (an ffmpeg the user approved from there).
    static Result<FfmpegTools, FfmpegError> check(const QString& ffmpegPath, bool probeOnPath = false);

    static QString parseVersion(const QByteArray& versionOutput);
    static QStringList parseEncoders(const QByteArray& encodersOutput);
};

}
