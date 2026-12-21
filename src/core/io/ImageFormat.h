#pragma once

#include "core/io/DocumentFormat.h"

#include <QByteArray>
#include <QCoreApplication>

#include <memory>
#include <vector>

namespace doodlebold {

// A picture file as a one-layer document (reading: the formats io::kAllowedPictureFormats lists) and the flattened canvas as a picture
// (writing: BMP, TGA and JPEG are written here so that the headers and JPEG options are exactly as chosen; PNG by QImageWriter).
class ImageFormat : public DocumentFormat {
public:
    enum class Encoder {
        Qt,
        Tga,
        Bmp,
        Jpeg
    };

    struct Spec {
        QString id;
        QString name;
        QStringList extensions;
        QByteArray qtFormat;  // QImageWriter format name; empty for a read-only format
        Encoder encoder = Encoder::Qt;
        Features features;
    };

    explicit ImageFormat(Spec spec) : m_spec(std::move(spec)) {}

    QString id() const override { return m_spec.id; }
    QString name() const override { return m_spec.name; }
    QStringList extensions() const override { return m_spec.extensions; }
    bool canRead() const override { return true; }
    bool canWrite() const override { return !m_spec.qtFormat.isEmpty() || m_spec.encoder != Encoder::Qt; }
    Features features() const override { return m_spec.features; }
    bool yieldsToPlugins() const override;
    bool recognizes(QIODevice& device) const override;

    FileResult<LoadedDocument> read(QIODevice& device) const override;
    FileResult<LoadedDocument> readScaledToFit(QIODevice& device) const override;
    FileResult<> write(const DocumentContent& content, QIODevice& device, const ExportOptions& options) const override;

private:
    Spec m_spec;
};

// Uncompressed 24-bit (opaque) or 32-bit (with alpha) truecolour TGA, rows bottom to top and no footer: byte for byte the
bool writeTga(const QImage& picture, QIODevice& device);

// Truecolour TGA (uncompressed or run-length encoded, 24 or 32 bits, any origin): the only TGA reader Doodlebold uses. Qt's and KDE's
// TGA readers are never offered a file (io::kAllowedPictureFormats says why), so a TGA this doesn't take (colour-mapped, greyscale,
// 16-bit) is refused. A null image means "not a file this reader handles". `tooLarge` is set to the picture's size when it is beyond
// `largestSide`. `truncated` is set when the header is a truecolour TGA's but the pixels it promises aren't all there. `spent` is set
// when the picture's bytes, taken from `budget` before it is made, are past it.
QImage readTruecolourTga(const QByteArray& data, file_limits::DecodeBudget& budget, QSize* tooLarge, bool* truncated, bool* spent,
                         int largestSide = kMaxCanvasSide);

// Windows bitmap, rows bottom to top: 24 bits with the 40-byte header for an opaque picture; 32 bits with the 108-byte V4
// header and BGRA masks for one with alpha. The picture's dots per metre are the pixel
// density.
bool writeBmp(const QImage& picture, QIODevice& device);

std::vector<std::unique_ptr<DocumentFormat>> builtInImageFormats();

}
