#pragma once

#include <QByteArray>
#include <QColor>
#include <QFile>
#include <QString>

#include <cstdint>
#include <optional>
#include <vector>

namespace doodlebold::test {

// A small GIF89a writer for the tests, from the format's published description: a global colour table, an optional NETSCAPE2.0
// loop count, and pictures each with its own rectangle, delay, disposal and transparent index. The picture data is LZW coded the
// simplest legal way: a clear code before the code table would grow, so every code is a palette index of one width.
struct GifTestPicture {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> indices;  // width × height palette indices, row by row
    int delayHundredths = 10;
    int disposal = 1;                  // 1 keep, 2 restore to background, 3 restore to previous
    std::optional<int> transparent;    // the index drawn as clear
};

struct GifTestFile {
    int width = 0;
    int height = 0;
    std::vector<QColor> palette;  // up to 4 colours: a 2-bit table
    int background = 0;
    std::optional<int> loop;      // NETSCAPE2.0's count: 0 forever, n repeats; none: no loop block (played once)
    std::vector<GifTestPicture> pictures;
};

inline void putShort(QByteArray& b, int v) {
    b.append(char(v & 0xff));
    b.append(char((v >> 8) & 0xff));
}

inline QByteArray lzwUncompressed(const std::vector<std::uint8_t>& indices) {
    constexpr int kMinCodeSize = 2;
    constexpr int kClear = 1 << kMinCodeSize;
    constexpr int kEnd = kClear + 1;
    constexpr int kWidth = kMinCodeSize + 1;
    // Indices between clear codes: one, so the decoder's table never reaches the next code width (plain, not small).
    constexpr int kRun = 1;
    std::vector<int> codes{kClear};
    int run = 0;
    for (const std::uint8_t i : indices) {
        if (run == kRun) {
            codes.push_back(kClear);
            run = 0;
        }
        codes.push_back(i);
        ++run;
    }
    codes.push_back(kEnd);
    QByteArray data;
    std::uint32_t bits = 0;
    int count = 0;
    for (const int c : codes) {
        bits |= std::uint32_t(c) << count;
        count += kWidth;
        while (count >= 8) {
            data.append(char(bits & 0xff));
            bits >>= 8;
            count -= 8;
        }
    }
    if (count > 0)
        data.append(char(bits & 0xff));
    QByteArray out(1, char(kMinCodeSize));
    constexpr int kSubBlock = 255;
    for (qsizetype at = 0; at < data.size(); at += kSubBlock) {
        const QByteArray part = data.mid(at, kSubBlock);
        out.append(char(part.size()));
        out.append(part);
    }
    out.append(char(0));
    return out;
}

inline QByteArray gifBytes(const GifTestFile& f) {
    QByteArray b("GIF89a");
    putShort(b, f.width);
    putShort(b, f.height);
    b.append(char(0x80 | 0x01));  // a global table of 2^(1+1) = 4 colours
    b.append(char(f.background));
    b.append(char(0));
    for (int i = 0; i < 4; ++i) {
        const QColor c = i < int(f.palette.size()) ? f.palette[std::size_t(i)] : QColor(Qt::black);
        b.append(char(c.red()));
        b.append(char(c.green()));
        b.append(char(c.blue()));
    }
    if (f.loop) {
        b.append(QByteArray("\x21\xff\x0bNETSCAPE2.0\x03\x01", 16));
        putShort(b, *f.loop);
        b.append(char(0));
    }
    for (const GifTestPicture& p : f.pictures) {
        b.append(QByteArray("\x21\xf9\x04", 3));
        b.append(char((p.disposal << 2) | (p.transparent ? 1 : 0)));
        putShort(b, p.delayHundredths);
        b.append(char(p.transparent.value_or(0)));
        b.append(char(0));
        b.append(char(0x2c));
        putShort(b, p.x);
        putShort(b, p.y);
        putShort(b, p.width);
        putShort(b, p.height);
        b.append(char(0));
        b.append(lzwUncompressed(p.indices));
    }
    b.append(char(0x3b));
    return b;
}

inline bool writeGif(const QString& path, const GifTestFile& f) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(gifBytes(f)) >= 0;
}

// A whole-canvas picture of one palette index.
inline GifTestPicture filledPicture(int width, int height, std::uint8_t index, int delayHundredths) {
    GifTestPicture p;
    p.width = width;
    p.height = height;
    p.indices.assign(std::size_t(width * height), index);
    p.delayHundredths = delayHundredths;
    return p;
}

}
