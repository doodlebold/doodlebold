#include "core/io/PictureFormats.h"

#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>

#include <algorithm>

namespace doodlebold::io {

namespace {

// Bytes read ahead to find a format's marks: as far as the furthest one reaches (WebP's, 4 bytes at offset 8).
constexpr qint64 kMarkBytes = 12;

// What one pixel of a decoded picture takes when the reader doesn't say before decoding, in bytes: RGBA with 16 bits a channel, the
// widest picture Qt gives for these formats (a 16-bit PNG).
constexpr std::int64_t kWidestPixelBytes = 8;

constexpr int kBitsPerByte = 8;

bool holdsMarks(const AllowedPictureFormat& format, const QByteArray& head) {
    if (format.marks[0].bytes.empty())
        return false;
    return std::ranges::all_of(format.marks, [&](const PictureMark& mark) {
        const auto at = qsizetype(mark.offset);
        return mark.bytes.empty() ||
               (head.size() >= at + qsizetype(mark.bytes.size()) &&
                std::string_view(head.constData() + at, mark.bytes.size()) == mark.bytes);
    });
}

QByteArray toQt(std::string_view format) {
    return QByteArray(format.data(), qsizetype(format.size()));
}

// The allowed format `device`'s content shows; else `named` if it is an allowed format without marks; else empty.
QByteArray allowedFormatOf(QIODevice& device, const QByteArray& named) {
    const QByteArray head = device.peek(kMarkBytes);
    for (const AllowedPictureFormat& f : kAllowedPictureFormats)
        if (holdsMarks(f, head))
            return toQt(f.qtFormat);
    for (const AllowedPictureFormat& f : kAllowedPictureFormats)
        if (f.marks[0].bytes.empty() && toQt(f.qtFormat) == named)
            return named;
    return {};
}

}

QStringList allowedPictureSuffixes() {
    const QList<QByteArray> readable = QImageReader::supportedImageFormats();
    QStringList out;
    for (const AllowedPictureFormat& f : kAllowedPictureFormats) {
        if (!readable.contains(toQt(f.qtFormat)))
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

bool openAllowedPicture(QImageReader& reader, QIODevice& device, const QByteArray& named) {
    const QByteArray format = allowedFormatOf(device, named);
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
    return !allowedFormatOf(file, allowedFormatForSuffix(QFileInfo(path).suffix())).isEmpty();
}

std::int64_t decodedPictureBytes(QSize size, const QImageReader& reader) {
    const QImage::Format format = reader.imageFormat();
    const std::int64_t pixelBytes =
        format == QImage::Format_Invalid ? kWidestPixelBytes : std::int64_t(QImage::toPixelFormat(format).bitsPerPixel()) / kBitsPerByte;
    return std::int64_t(std::max(0, size.width())) * std::max(0, size.height()) * std::max<std::int64_t>(1, pixelBytes);
}

}
