#include "core/document/Clipboard.h"

#include "core/io/FileLimits.h"
#include "core/io/PictureFormats.h"
#include "core/transform/Lift.h"

#include <QBuffer>
#include <QGuiApplication>
#include <QImageReader>
#include <QMimeData>

#include <algorithm>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace doodlebold {

ClipboardImage ClipboardImage::centred(const QImage& picture, const QSize& canvas) {
    return {picture.convertToFormat(QImage::Format_RGBA8888),
            QPoint((canvas.width() - picture.width()) / 2, (canvas.height() - picture.height()) / 2), QImage()};
}

namespace clipboard {

namespace {

// The start of every MIME type of a picture.
constexpr QLatin1StringView kPictureTypes("image/");

// Qt's name for the clipboard format Windows programs call "PNG", which many offer beside a bitmap.
constexpr QLatin1StringView kWindowsPng("application/x-qt-windows-mime;value=\"PNG\"");

QString mimeTypeOf(const io::AllowedPictureFormat& format) {
    return QString::fromLatin1(format.mimeType.data(), qsizetype(format.mimeType.size()));
}

bool offersAllowedBytes(const QMimeData& mime) {
    return std::ranges::any_of(io::kAllowedPictureFormats, [&mime](const io::AllowedPictureFormat& f) {
        return !f.mimeType.empty() && mime.hasFormat(mimeTypeOf(f));
    });
}

bool takesSystemPicture(const QMimeData& mime, SystemPicture system) {
    if (system == SystemPicture::Never || !mime.hasImage())
        return false;
    const QStringList types = mime.formats();
    return std::ranges::none_of(types, [](const QString& type) { return type.startsWith(kPictureTypes); });
}

// The bytes as a picture of the allowed format their content shows, its claimed size within the decode budget before it is decoded.
QImage decodedPicture(const QByteArray& bytes) {
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader;
    if (!io::openAllowedPicture(reader, buffer))
        return {};
    const QSize claimed = reader.size();
    file_limits::DecodeBudget budget;
    if (!claimed.isValid() || !budget.take(io::decodedPictureBytes(claimed, reader)))
        return {};
    return reader.read();
}

#ifdef Q_OS_WIN
// Whether a program offers bytes under Qt's own name for a picture. Qt decodes those by their content among every installed picture
// reader, and takes them before a Windows bitmap beside them. A Qt program's own picture isn't offered so, but as Windows' formats.
bool offersBytesAsQtPicture() {
    static const UINT format = RegisterClipboardFormatW(L"application/x-qt-image");
    return IsClipboardFormatAvailable(format);
}
#endif

}

SystemPicture systemPictureHere() {
    const QString platform = QGuiApplication::platformName();
#ifdef Q_OS_WIN
    if (platform == QLatin1String("windows") && offersBytesAsQtPicture())
        return SystemPicture::Never;
#endif
    return platform == QLatin1String("xcb") || platform.startsWith(QLatin1String("wayland")) ? SystemPicture::Never
                                                                                             : SystemPicture::WhenNoPictureBytes;
}

QImage pastedPicture(const QMimeData& mime, SystemPicture system) {
    for (const io::AllowedPictureFormat& f : io::kAllowedPictureFormats) {
        if (f.mimeType.empty() || !mime.hasFormat(mimeTypeOf(f)))
            continue;
        if (QImage picture = decodedPicture(mime.data(mimeTypeOf(f))); !picture.isNull())
            return picture;
    }
    if (takesSystemPicture(mime, system))
        return qvariant_cast<QImage>(mime.imageData());
    return decodedPicture(mime.data(kWindowsPng));
}

bool offersPicture(const QMimeData& mime, SystemPicture system) {
    return offersAllowedBytes(mime) || takesSystemPicture(mime, system) || mime.hasFormat(kWindowsPng);
}

std::optional<ClipboardImage> copy(const TiledImage& pixels, const SelectionMask* selection) {
    TiledImage part = selection ? transform::liftSelection(pixels, *selection).part : pixels;
    const QRect bounds = part.contentBounds(true).intersected(part.rect());
    if (bounds.isEmpty())
        return std::nullopt;
    QImage image(bounds.size(), QImage::Format_RGBA8888);
    QImage onWhite(bounds.size(), QImage::Format_RGB888);
    for (int y = 0; y < bounds.height(); ++y) {
        std::uint8_t* out = image.scanLine(y);
        std::uint8_t* flat = onWhite.scanLine(y);
        for (int x = 0; x < bounds.width(); ++x, out += 4, flat += 3) {
            const auto p = part.pixel(bounds.left() + x, bounds.top() + y);
            const int a = p[3];
            for (int c = 0; c < 3; ++c) {
                out[c] = a == 0 ? 0 : static_cast<std::uint8_t>(std::min(255, (p[std::size_t(c)] * 255 + a / 2) / a));
                flat[c] = toUnorm8(p[std::size_t(c)] + (kChannelOne - a));
            }
            out[3] = toUnorm8(a);
        }
    }
    return ClipboardImage{std::move(image), bounds.topLeft(), std::move(onWhite)};
}

LayerNode copyLayer(const LayerNode& node, const SelectionMask* selection) {
    LayerNode copy = node;  // shares tiles until either side is painted
    if (!selection)
        return copy;
    copy.props.styles = {};  // a cut-out would get edges the layer doesn't have
    if (copy.isFolder()) {
        for (LayerNode& child : copy.children)
            child = copyLayer(child, selection);
        return copy;
    }
    copy.pixels = transform::liftSelection(node.pixels, *selection).part;
    if (copy.isText()) {  // part of its text can't be kept as text
        copy.props.kind = LayerKind::Raster;
        copy.text.reset();
    }
    return copy;
}

bool holdsPixels(const LayerNode& node) {
    return !node.pixels.isEmpty() || std::ranges::any_of(node.children, [](const LayerNode& c) { return holdsPixels(c); });
}

TiledImage toPixels(const ClipboardImage& clip, const QSize& canvas) {
    TiledImage out(canvas);
    const QImage img = clip.image.convertToFormat(QImage::Format_RGBA8888);
    // All of it, past the canvas too, as far as a layer keeps pixels: a move brings that part into view.
    const QRect area = QRect(clip.offset, img.size()).intersected(out.paintArea());
    for (int y = area.top(); y <= area.bottom(); ++y) {
        const std::uint8_t* in = img.constScanLine(y - clip.offset.y()) + (area.left() - clip.offset.x()) * 4;
        const int ty = TiledImage::tileOf(y);
        for (int x = area.left(); x <= area.right(); ++x, in += 4) {
            if (in[3] == 0)
                continue;
            const int a = fromUnorm8(in[3]);
            const int tx = TiledImage::tileOf(x);
            Channel* p = out.writableTile(tx, ty)->at(x - tx * Tile::kSize, y - ty * Tile::kSize);
            for (int c = 0; c < 3; ++c)
                p[c] = static_cast<Channel>(mulChannel(fromUnorm8(in[c]), a));
            p[3] = static_cast<Channel>(a);
        }
    }
    return out;
}

}
}
