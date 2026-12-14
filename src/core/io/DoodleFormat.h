#pragma once

#include "core/io/DocumentFormat.h"

#include <QCoreApplication>

#include <array>
#include <cstdint>
#include <cstring>

namespace doodlebold {

// Doodlebold's own format, ".doodle": lossless, versioned, chunked and checksummed.
class DoodleFormat : public DocumentFormat {
public:
    // The one version this build reads and writes; a file of any other is refused. Chunks: the manifest (MNFT, compressed JSON
    // with the layer tree; a layer stores its blend mode's name and any paper settings), one LAYR per raster layer in the file's
    // pixel scale (Channel.h), LMSK for masks, SELM for the selection, the timelapse recording if there is one (TLPS, TLST), END.
    static constexpr std::uint32_t kVersion = 10;
    // A canvas with frames, sound clips or a video is written as this version, which adds to the manifest an "animation" object
    // (the frames with their own layers, the sound clips and the video's path), after the stack's layers the
    // LAYR and LMSK chunks of the other frames' layers, frame by frame, and after SELM one SOND chunk per sound clip. Both
    // versions are read. Not 11: earlier builds wrote their canvases with frames as 11, in a layout this version doesn't read,
    // so those stay refused as another version's files.
    // Version 21 has tracks: the "animation" object lists them, each with its frames, and the pixel chunks of the frames' own
    // layers follow track by track. Version 22 adds sound and video tracks (a track's "kind", a clip's "track") and locks.
    // Version 22 is written again since layers stopped being shared, with an empty canvas-wide "shared" list, so the release
    // that wrote it (0.1.4) opens these files. Versions 20 (one row of frames, before tracks) and 21 (clips in rows of a sound
    // lane) are still read, and so is 23, which a build between releases wrote: a track listed its "shared" layers, and a
    // hidden track held them ("sharedLayers", their pixel chunks after its frames'). Shared layers, a version 22 file's
    // canvas-wide ones or a version 23 file's, become the own layers of the frame at the playhead.
    // A frame on Hold Always carries "holdAlways", which older readers leave out, reading it as its plain "hold".
    static constexpr std::uint32_t kAnimationVersion = 22;
    // An animation some of whose tiles are 8-bit ones (a picture from a video) is written as this version, as 22 but with those
    // tiles in a smaller codec (DoodleFormat.cpp's Codec::EightBitPlanes): about 40 % smaller for video. 0.1.4 can't open it.
    // An ordinary picture never uses it, and keeps version 10 and the codecs it has (decided 2026-12-13).
    static constexpr std::uint32_t kEightBitVersion = 24;
    static constexpr std::uint32_t kTrackSharedVersion = 23;
    static constexpr std::uint32_t kFramesTracksVersion = 21;
    static constexpr std::uint32_t kOneTrackVersion = 20;

    // With a frame store, an animation's frames away from the playhead are read from the file when first needed (opening on
    // demand). This reads into the store every frame still waiting in the file at `path`, so the file can be moved, deleted or
    // written over: a frame read once never reads its file again. Saving over the file does it itself.
    static void readFramesWaitingIn(const QString& path);

    QString id() const override { return QStringLiteral("doodle"); }
    QString name() const override { return QCoreApplication::translate("DoodleFormat", "Doodlebold canvas"); }
    QStringList extensions() const override { return {QStringLiteral("doodle")}; }
    bool canRead() const override { return true; }
    bool canWrite() const override { return true; }
    bool isLossless() const override { return true; }
    Features features() const override { return {.layers = true, .alpha = true}; }
    bool recognizes(QIODevice& device) const override;

    FileResult<LoadedDocument> read(QIODevice& device) const override;
    FileResult<> write(const DocumentContent& content, QIODevice& device, const ExportOptions& options) const override;
};

// The chunks of .doodle files, checksummed: type, 64-bit length, payload, CRC-32. They follow a 12-byte header (magic, version).
namespace doodle_file {

struct Chunk {
    std::array<char, 4> type{};
    QByteArray payload;
    bool is(const char t[4]) const { return std::memcmp(type.data(), t, 4) == 0; }
};

bool writeChunk(QIODevice& device, const char type[4], const QByteArray& payload);
FileResult<Chunk> readChunk(QIODevice& device);

}

}
