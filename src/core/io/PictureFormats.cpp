#include "core/io/PictureFormats.h"

#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>

#include <algorithm>

namespace doodlebold::io {

namespace {

// Bytes read ahead to find a format's mark: as many as the longest one has (PNG's).
constexpr qint64 kMarkBytes = 8;

// What one pixel of a decoded picture takes when the reader doesn't say before decoding, in bytes: RGBA with 16 bits a channel, the
// widest picture Qt gives for these formats (a 16-bit PNG).
constexpr std::int64_t kWidestPixelBytes = 8;

constexpr int kBitsPerByte = 8;

QByteArray toQt(std::string_view text) {
    return QByteArray(text.data(), qsizetype(text.size()));
}

// The allowed format `device`'s content shows (never one without a mark); else empty.
QByteArray allowedFormatOf(QIODevice& device) {
    const QByteArray head = device.peek(kMarkBytes);
    for (const AllowedPictureFormat& f : kAllowedPictureFormats)
        if (!f.mark.empty() && head.startsWith(toQt(f.mark)))
            return toQt(f.qtFormat);
    return {};
}

}

QStringList allowedPictureSuffixes() {
    const QList<QByteArray> readable = QImageReader::supportedImageFormats();
    QStringList out;
    for (const AllowedPictureFormat& f : kAllowedPictureFormats) {
        // A format without a mark (TGA) is read by Doodlebold's own reader, whatever Qt has.
        if (!f.mark.empty() && !readable.contains(toQt(f.qtFormat)))
            continue;
        for (std::string_view suffix : f.suffixes)
            if (!suffix.empty())
                out << QString::fromLatin1(suffix.data(), qsizetype(suffix.size()));
    }
    return out;
}

QByteArray allowedFormatForSuffix(const QString& suffix) {
    const QString lower = suffix.toLower();
    for (const AllowedPictureFormat& f : kAllowedPictureFormats)
        for (std::string_view s : f.suffixes)
            if (!s.empty() && lower == QLatin1String(s.data(), qsizetype(s.size())))
                return toQt(f.qtFormat);
    return {};
}

bool namesTga(const QString& suffix) {
    return allowedFormatForSuffix(suffix) == QByteArrayLiteral("tga");
}

bool openAllowedPicture(QImageReader& reader, QIODevice& device) {
    const QByteArray format = allowedFormatOf(device);
    if (format.isEmpty())
        return false;
    // Turned off before the reader makes its handler: with it on, Qt asks every plugin when the named one refuses the bytes.
    reader.setAutoDetectImageFormat(false);
    reader.setDecideFormatFromContent(false);
    reader.setFormat(format);
    reader.setDevice(&device);
    return true;
}

bool isAllowedPictureFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    return namesTga(QFileInfo(path).suffix()) || !allowedFormatOf(file).isEmpty();
}

std::int64_t decodedPictureBytes(QSize size, const QImageReader& reader) {
    const QImage::Format format = reader.imageFormat();
    const std::int64_t pixelBytes =
        format == QImage::Format_Invalid ? kWidestPixelBytes : std::int64_t(QImage::toPixelFormat(format).bitsPerPixel()) / kBitsPerByte;
    return std::int64_t(std::max(0, size.width())) * std::max(0, size.height()) * std::max<std::int64_t>(1, pixelBytes);
}

}
