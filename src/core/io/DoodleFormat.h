#pragma once

#include "core/io/DocumentFormat.h"

#include <QCoreApplication>

#include <array>
#include <functional>
#include <cstdint>
#include <cstring>

namespace doodlebold {

struct Tile;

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
    // A frame on Hold Always carries "holdAlways", which older readers leave out, reading it as its plain "hold". A plain hold past
    // AnimationFrame::kMaxHold, which such a frame leaves when it stops being one, carries "fullHold" beside a "hold" cut to that, and
    // older readers leave it out too (since 2026-12-30; until then the file held the cut hold alone, and the timing was lost).
    static constexpr std::uint32_t kAnimationVersion = 22;
    // An animation some of whose tiles are 8-bit ones (a picture from a video) is written as this version, as 22 but with those
    // tiles in a smaller codec (DoodleFormat.cpp's Codec::EightBitPlanes): about 40 % smaller for video. 0.1.4 can't open it.
    // An ordinary picture never uses it, and keeps version 10 and the codecs it has (decided 2026-12-13).
    static constexpr std::uint32_t kEightBitVersion = 24;
    // An animation some of whose tiles are written once and pointed at from every other place with the same pixels (storage item
    // 3, DoodleFormat.cpp's Codec::SameAs): 94 % smaller for frames duplicated and partly redrawn, 63 % for a still camera's
    // footage without grain (bench formats). 0.1.4 can't open it; an animation without a repeated tile keeps 22 or 24
    // (decided 2026-12-13).
    static constexpr std::uint32_t kSharedTilesVersion = 25;
    // A canvas, a still picture or an animation, any of whose layer masks holds something past the canvas's edge (moved there,
    // as a layer's pixels are kept: SelectionMask::keepOffCanvas), or whose masked layers paint there, is written as this
    // version: as the version it would otherwise be, with those masks' tiles past the canvas too, as they are. In an earlier
    // version a mask ends at the canvas, and is read as showing its layer's paint past it (showPaintPastCanvas), as that paint
    // showed then; a canvas that needs nothing of this keeps that version, so earlier builds open it. 0.1.51 can't open this
    // one (2026-12-17).
    static constexpr std::uint32_t kOffCanvasMaskVersion = 26;
    // A canvas any of whose layer tiles is packed after saying what it holds (DoodleFormat.cpp's Codec::Split, SplitTileCodec.h:
    // flat tiles, constant and 8-bit channels, straight 8-bit colour, no colour where alpha is 0, palettes, then today's planes
    // and zlib) is written as this version; a tile Split doesn't pack smaller is Raw, as before. In practice every canvas with
    // paint is, so 0.1.52 and earlier can't open what this build saves (decided 2026-12-18; it ends the 2026-12-13 rule that a
    // still keeps version 10). It allows everything 26 does, and is written over the version the
    // canvas would otherwise be. An animation's tiles take Split in place of EightBitPlanes, which every version from 24 still
    // reads.
    static constexpr std::uint32_t kSplitTilesVersion = 27;
    // A canvas any of whose layer tiles is packed with a model of its pixels (DoodleFormat.cpp's Codec::Modelled,
    // ModelledTileCodec.h: Split's plan, the median predictor, an adaptive range coder) is written as this version; a tile it
    // doesn't pack smaller is Split or Raw, as in 27. It allows everything 27 does, and is written over the version the canvas
    // would otherwise be. 0.1.52 and the builds that write 27 can't open it (decided 2026-12-19: about 11 % smaller on the
    // artist's file and 15 % on the research corpus, for opening about 3 times slower in decoding).
    static constexpr std::uint32_t kModelledTilesVersion = 28;
    // A canvas with composites (Composites.h), used or not, and only such a canvas: its header says so from the first byte. All of 28,
    // and in the manifest's animation `composites` and `nextCompositeId`, a block as a frame with `composite` and `beats` in place of
    // its layers and hold, and the composites' frames' chunks after the tracks'. Its stack may be empty, with a block the only thing
    // shown. Always the canvas's own timeline, also when saved with a composite open. No block is inside a composite. A composite's
    // own colour is one more value of it, `colour`: the builds that wrote 29 before it read past it (2026-12-22).
    static constexpr std::uint32_t kCompositesVersion = 29;
    // A canvas any of whose layers, on the canvas, in a frame or in a composite, has styles (LayerStyles.h): its header says so from
    // the first byte. All of 29, and in the manifest `globalLight`, a layer's `styles`, and `patterns`, the pictures their Pattern
    // Overlays use, each once, whose pixels follow the manifest in one PTRN chunk each, in its order. Composites are there only where the
    // animation has a `composites` list. A damaged style or picture is left out, and the file opens with a note of it.
    static constexpr std::uint32_t kStylesVersion = 30;
    static constexpr std::uint32_t kTrackSharedVersion = 23;
    static constexpr std::uint32_t kFramesTracksVersion = 21;
    static constexpr std::uint32_t kOneTrackVersion = 20;

    // With a frame store, an animation's frames away from the playhead are read from the file when needed (opening on demand),
    // and after Save or Save As (saveKeepingFrames) every frame written has the new file as its copy (storage item 1).
    // Elsewhere than Windows the file is held open, so the frames survive it being moved, deleted, or saved over by rename (the
    // old file stays readable while frames refer to it). On Windows it is opened for each read: a held file could stop a save
    // over it by rename, so moving or deleting it there damages the frames that are only in it.
#ifdef Q_OS_WIN
    static constexpr bool kHoldsSavedFiles = false;
#else
    static constexpr bool kHoldsSavedFiles = true;
#endif
    // Reads into the store every frame whose copy is the file at `path`, so it can be moved, deleted or written over: a restored
    // recovery copy, which is moved and later deleted. Saving over a file does it itself where files aren't held open.
    static void readFramesWaitingIn(const QString& path);
    // Save and Save As of a canvas: written as write() writes it, committed, then every frame written has the new file as its
    // copy, and the store keeps only the frames changed since. Not for exports or recovery copies, whose files don't last.
    // Like recovery copies it is written to a temporary file beside `path` (io::ReplacingFile), read back whole through the reader
    // and compared with what was written (every layer, mask, text, the selection, every frame, sound and the manifest), and only
    // then put in the file's place; if anything differs, or can't be written or read, the old file stays as it was and the error
    // says what (the painter sees it), and the temporary file is removed. Each layer is compared as it is read and then let go,
    // and frames one at a time, so the check holds about one layer more than the canvas, not a second canvas.
    // Only what lies on the canvas is written, of every layer (text layers apart), mask and frame (cropToCanvas), with no
    // question asked. The open canvas keeps what it has past the edge, its frames too: a frame cropped in the file doesn't take
    // the file as its copy.
    static FileResult<> saveKeepingFrames(const DocumentContent& content, const QString& path);
    // A recovery copy (RecoveryStore): frames that are in a saved file still as it was are written as references into it, not as
    // their pixels (storage item 2), so a copy holds only the frames changed since the last save. Restoring checks each file is
    // still the one pointed at (its size, time and the frames' chunk CRCs); frames from one that isn't come back blank, and the
    // loaded file's notes name it and say how many. Only recovery copies have references.
    static FileResult<> writeRecoveryCopy(const DocumentContent& content, const QString& path);
    // Reads a recovery copy, following its references (writeRecoveryCopy). Any other reading refuses a file that has them.
    static FileResult<LoadedDocument> loadRecoveryCopy(const QString& path);
    // The bytes a tile of an animation's frame takes in its file, as it is written there: for Add Video's estimate.
    static std::size_t animationTileBytes(const Tile& tile);
    // The tile codecs writings use: Modelled (kModelledTilesVersion), with Split and Raw where they pack smaller, as they do
    // unless told otherwise; Split and Raw alone, as the builds that wrote kSplitTilesVersion did; or Earlier, the codecs every
    // version before it has, as 0.1.52 wrote them. Tests make the files of earlier builds this way.
    enum class TileCodecs { Modelled, Split, Earlier };
    static void setTileCodecsWritten(TileCodecs codecs);
    // Faults a test puts into Save and recovery copies (saveKeepingFrames, writeRecoveryCopy), to see that a save that goes wrong
    // keeps the old file whole: `written` is given the temporary file's path once it is written, before it is read back (to damage
    // it, or to end the process there); `readLayer` each layer of the canvas as it is read back, with its mask (a folder's mask
    // alone), and `readSelection` the selection, before each is compared; `readBack` the rest of the canvas read back (settings,
    // layer list, frames, sounds), before it is compared; `replacing` the path of the file about to be replaced, with this program's
    // readers kept out of it (io::FileSwap), and false has the replacing fail, as where another program holds the file. With
    // `closesFiles`, saved files aren't held open wherever this runs, as where kHoldsSavedFiles is false. None in the program.
    struct SaveFaults {
        std::function<void(const QString& temporaryPath)> written;
        std::function<void(DocumentContent& readBack)> readBack;
        std::function<void(LayerNode& read)> readLayer;
        std::function<void(SelectionMask& read)> readSelection;
        std::function<bool(const QString& target)> replacing;
        bool closesFiles = false;
    };
    static void setSaveFaultsForTests(SaveFaults faults);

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
