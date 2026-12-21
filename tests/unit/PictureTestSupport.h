#pragma once

// Inputs for the tests of which picture formats Doodlebold reads (io::kAllowedPictureFormats): files of other formats under an
// allowed name, and pictures that claim more than they hold.

#include "core/io/ByteIO.h"
#include "core/io/FileLimits.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QSize>
#include <QStandardPaths>
#include <QString>

#include <cstdint>
#include <memory>

#include "miniz.h"

namespace doodlebold::testing {

// An Encapsulated PostScript file that fills a 20 point square: what a PostScript picture reader hands to Ghostscript.
inline constexpr char kPostScriptSquare[] = "%!PS-Adobe-3.0 EPSF-3.0\n"
                                            "%%BoundingBox: 0 0 20 20\n"
                                            "newpath 0 0 moveto 20 0 lineto 20 20 lineto closepath fill\n"
                                            "showpage\n";

// A 2 × 2 grey picture as a binary PPM, a format Qt reads with no plugin, so a test of refusing it runs on every machine.
inline QByteArray ppmPicture() {
    constexpr int kSide = 2;
    constexpr char kGrey = 0x40;
    constexpr int kChannels = 3;
    return QByteArray("P6\n2 2\n255\n") + QByteArray(kSide * kSide * kChannels, kGrey);
}

// A 4 × 4 square as SVG (Qt's plugin reads it where installed).
inline QByteArray svgPicture() {
    return QByteArray(R"(<svg xmlns="http://www.w3.org/2000/svg" width="4" height="4"><rect width="4" height="4"/></svg>)");
}

// A 4 × 4 gradient as lossless WebP (Qt's plugin reads it where installed), written out so that the test needs no WebP writer.
inline QByteArray webpPicture() {
    return QByteArray::fromHex(
        "5249464638000000574542505650384c2b0000002f03c000007f40906d33b022dc1fe90cc33380f35f840c00cb3be42a10d1ff8040806870244fb88888486300");
}

// While it lives, Qt offers the picture readers the program has. KDE's PostScript reader offers itself only in a GUI application, as
// Doodlebold is, so one is made (offscreen) when the test has none. It goes with this, as the tests after it in the same process expect
// no application (a frame store's queued reports, for one).
class ProgramReaders {
public:
    ProgramReaders() {
        if (QCoreApplication::instance())
            return;
        qputenv("QT_QPA_PLATFORM", "offscreen");  // never a real display: the unit tests' environment doesn't set it
        m_app = std::make_unique<QGuiApplication>(argc(), argv());
    }
    // Whether Qt here reads PostScript (KDE's image plugins) and Ghostscript, which that reader runs, is installed.
    static bool readPostScript() {
        return QImageReader::supportedImageFormats().contains("eps") && !QStandardPaths::findExecutable(QStringLiteral("gs")).isEmpty();
    }

private:
    static int& argc() {
        static int count = 1;
        return count;
    }
    static char** argv() {
        static char name[] = "doodlebold_unit_tests";
        static char* values[] = {name, nullptr};
        return values;
    }
    std::unique_ptr<QGuiApplication> m_app;
};

inline bool writeFile(const QString& path, const QByteArray& bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
}

// A PNG chunk: its length, type, data and CRC (the PNG specification).
inline void pngChunk(io::ByteWriter& out, const char* type, const QByteArray& data) {
    constexpr std::size_t kTypeBytes = 4;
    const QByteArray typed = QByteArray(type, kTypeBytes) + data;
    out.u32(std::uint32_t(data.size()));
    out.bytes(typed);
    out.u32(std::uint32_t(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char*>(typed.constData()), size_t(typed.size()))));
}

// A PNG whose header claims an 8-bit RGBA picture of `size`, with pixel data for one row only: a reader that checks the claimed size
// first refuses it as too large, one that decodes first finds it cut short.
inline QByteArray pngClaiming(QSize size) {
    constexpr int kBitDepth = 8;
    constexpr int kRgbaColourType = 6;
    constexpr int kRgbaBytes = 4;
    io::ByteWriter header(io::ByteOrder::Big);
    header.u32(std::uint32_t(size.width()));
    header.u32(std::uint32_t(size.height()));
    header.u8(kBitDepth);
    header.u8(kRgbaColourType);
    header.u8(0);  // deflate, adaptive filtering, no interlace
    header.u8(0);
    header.u8(0);
    const QByteArray row(1 + qsizetype(size.width()) * kRgbaBytes, '\0');  // its filter byte, then the pixels
    mz_ulong packedSize = mz_compressBound(mz_ulong(row.size()));
    QByteArray packed(qsizetype(packedSize), Qt::Uninitialized);
    mz_compress(reinterpret_cast<unsigned char*>(packed.data()), &packedSize, reinterpret_cast<const unsigned char*>(row.constData()),
                mz_ulong(row.size()));
    packed.truncate(qsizetype(packedSize));
    io::ByteWriter out(io::ByteOrder::Big);
    out.bytes("\x89PNG\r\n\x1A\n", 8);
    pngChunk(out, "IHDR", header.take());
    pngChunk(out, "IDAT", packed);
    pngChunk(out, "IEND", {});
    return out.take();
}

// A 2 × 2 TGA header (the format's published layout, 18 bytes, rows top to bottom) for the TGAs below.
inline QByteArray tgaHeader(int colourMapType, int imageType, int mapEntries, int mapEntryBits, int depth) {
    constexpr int kHeaderBytes = 18;
    constexpr int kSide = 2;
    constexpr char kTopToBottom = 0x20;
    QByteArray b(kHeaderBytes, 0);
    b[1] = char(colourMapType);
    b[2] = char(imageType);
    b[5] = char(mapEntries);  // the map's length, low byte (the map starts at entry 0)
    b[7] = char(mapEntryBits);
    b[12] = char(kSide);  // width, low byte
    b[14] = char(kSide);  // height, low byte
    b[16] = char(depth);
    b[17] = kTopToBottom;
    return b;
}

// TGAs that Doodlebold's own reader (truecolour, 24 or 32 bits) doesn't take, though KDE's TGA reader reads each: a colour-mapped one
// (type 1, two 24-bit map entries), a greyscale one (type 3) and a 16-bit truecolour one (type 2).
inline QByteArray colourMappedTga() {
    return tgaHeader(1, 1, 2, 24, 8) + QByteArray("\x00\x00\xFF\xFF\xFF\xFF", 6) + QByteArray("\x00\x01\x01\x00", 4);
}
inline QByteArray greyscaleTga() {
    return tgaHeader(0, 3, 0, 0, 8) + QByteArray("\x10\x80\xC0\xFF", 4);
}
inline QByteArray sixteenBitTga() {
    constexpr int kPixelBytes = 2 * 2 * 2;
    return tgaHeader(0, 2, 0, 0, 16) + QByteArray(kPixelBytes, '\x1F');
}

// A white PNG of `size` saved at `path`: small on disk whatever its size, as it deflates to almost nothing.
inline bool saveBlankPng(const QString& path, QSize size) {
    QImage blank(size, QImage::Format_RGB32);
    blank.fill(Qt::white);
    return blank.save(path, "PNG");
}

// Sets the decode budget for as long as it lives.
struct DecodeBudgetOf {
    explicit DecodeBudgetOf(std::int64_t bytes) { file_limits::decodeBudgetOverride() = bytes; }
    ~DecodeBudgetOf() { file_limits::decodeBudgetOverride() = 0; }
    DecodeBudgetOf(const DecodeBudgetOf&) = delete;
    DecodeBudgetOf& operator=(const DecodeBudgetOf&) = delete;
};

}
