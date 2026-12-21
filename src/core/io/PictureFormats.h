#pragma once

#include <QByteArray>
#include <QSize>
#include <QStringList>

#include <array>
#include <cstdint>
#include <string_view>

class QIODevice;
class QImageReader;

// The picture formats Doodlebold decodes, and nothing else: every picture read (Open, Import, brush packs, the brushes folder) goes
// through them. Qt would otherwise pick a reader by the file's content among every installed image plugin, and some of those parse
// large formats in this process or hand the file to an outside program (KDE's PostScript reader runs Ghostscript), so a picture
// someone sent could reach any of them. The list is PNG, JPEG, BMP, TGA and GIF.
namespace doodlebold::io {

struct AllowedPictureFormat {
    std::string_view qtFormat;                 // Qt's reader name
    std::array<std::string_view, 2> suffixes;  // lower case; empty past the last
    std::string_view mark;                     // the bytes a file of the format starts with; empty for one known only by its name
    // What another program calls the format on the clipboard; empty for one not taken from it (TGA: with no mark, any bytes under its
    // name would be read as TGA).
    std::string_view mimeType;
};

// Looked for in this order. TGA has no mark, so a TGA is read only when its name says so, and only by Doodlebold's own reader
// (readTruecolourTga in ImageFormat.h): Qt's and KDE's TGA readers are never offered a file, and openAllowedPicture never picks it.
inline constexpr std::array<AllowedPictureFormat, 5> kAllowedPictureFormats{{
    {"png", {"png", {}}, std::string_view("\x89PNG\r\n\x1A\n", 8), "image/png"},
    {"jpeg", {"jpg", "jpeg"}, std::string_view("\xFF\xD8\xFF", 3), "image/jpeg"},
    {"bmp", {"bmp", {}}, "BM", "image/bmp"},
    {"gif", {"gif", {}}, "GIF8", "image/gif"},
    {"tga", {"tga", {}}, {}, {}},
}};

// The suffixes of the allowed formats read on this machine, lower case: PNG and BMP always, TGA always (read by Doodlebold itself), the
// rest where Qt's plugins for them are installed. For file dialogs and for which files of a folder are pictures.
QStringList allowedPictureSuffixes();

// Whether a file name's suffix names TGA, which only Doodlebold's own reader reads.
bool namesTga(const QString& suffix);

// The allowed format a file name's suffix names; empty if none.
QByteArray allowedFormatForSuffix(const QString& suffix);

// Points `reader` at `device` for the allowed format its content shows, with Qt's own detection turned off so that no other reader is
// ever offered the bytes. False if it is none of them. A format without a mark (TGA) is never picked: Doodlebold reads it itself.
bool openAllowedPicture(QImageReader& reader, QIODevice& device);

// Whether the file at `path` is a picture Doodlebold would read: one openAllowedPicture opens, or a TGA by its name.
bool isAllowedPictureFile(const QString& path);

// What a picture of `size` takes once decoded, in bytes, for the QImage format `reader` says it decodes to (before it decodes), the
// widest these formats give when the reader doesn't say.
std::int64_t decodedPictureBytes(QSize size, const QImageReader& reader);

}
