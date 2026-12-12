#include "core/layers/CanvasBackground.h"

#include <algorithm>
#include <array>

namespace doodlebold {

namespace {

struct ModeNames {
    BackgroundMode mode;
    const char* key;
    const char* label;
};

constexpr std::array<ModeNames, kBackgroundModeCount> kNames{{
    {BackgroundMode::White, "white", "White"},
    {BackgroundMode::Black, "black", "Black"},
    {BackgroundMode::Color, "color", "Color"},
    {BackgroundMode::TransparencyBrightChecker, "transparency-bright-checker", "Transparent (Light Checker)"},
    {BackgroundMode::TransparencyDarkChecker, "transparency-dark-checker", "Transparent (Dark Checker)"},
    {BackgroundMode::TransparencyWhite, "transparency-white", "Transparent (White)"},
    {BackgroundMode::TransparencyBlack, "transparency-black", "Transparent (Black)"},
    {BackgroundMode::TransparencyColor, "transparency-color", "Transparent (Color)"},
}};

// The checkerboard's squares grow with the canvas, so a huge canvas seen whole at fit zoom still shows them: fixed 10 px squares
// on a 15000 px canvas came out under one screen pixel and averaged to flat grey. Whole canvas pixels keep the edges crisp at
// 100 %. Still open (TODO(reimplement)): the squares' colours, and whether they should follow the screen instead of the canvas.
constexpr int kCheckerSquareLeast = 10;  // canvas px: the smallest square, the size every canvas had before the squares grew
// Squares along the canvas's longer side once that side passes 1000 px (kCheckerSquareLeast × this), so a canvas seen whole shows
// as many squares as a 1000 px one always did, and canvases up to that size keep their old squares.
constexpr int kCheckerSquaresAlongLongSide = 100;
constexpr QRgb kBrightA = 0xffffffff, kBrightB = 0xffcccccc;
constexpr QRgb kDarkA = 0xff666666, kDarkB = 0xff444444;

// The square for a canvas of `canvas` pixels: its longer side shared among kCheckerSquaresAlongLongSide, rounded to whole pixels.
int checkerSquare(const QSize& canvas) {
    const int longSide = std::max(canvas.width(), canvas.height());
    return std::max(kCheckerSquareLeast, (longSide + kCheckerSquaresAlongLongSide / 2) / kCheckerSquaresAlongLongSide);
}

}

CanvasBackground CanvasBackground::fromPaper(const QColor& paper) {
    CanvasBackground b;
    if (paper.alpha() == 0) {
        b.mode = BackgroundMode::TransparencyWhite;
        return b;
    }
    const QColor opaque(paper.red(), paper.green(), paper.blue());
    if (opaque == QColor(Qt::white))
        return b;
    b.mode = opaque == QColor(Qt::black) ? BackgroundMode::Black : BackgroundMode::Color;
    if (b.mode == BackgroundMode::Color)
        b.color = opaque;
    return b;
}

QColor CanvasBackground::paperColor() const {
    switch (mode) {
    case BackgroundMode::White:
    case BackgroundMode::TransparencyWhite:
    case BackgroundMode::TransparencyBrightChecker: return QColor(Qt::white);
    case BackgroundMode::Black:
    case BackgroundMode::TransparencyBlack: return QColor(Qt::black);
    case BackgroundMode::TransparencyDarkChecker: return QColor::fromRgb(kDarkA);
    case BackgroundMode::Color:
    case BackgroundMode::TransparencyColor: break;
    }
    return QColor(color.red(), color.green(), color.blue());
}

Backdrop CanvasBackground::backdrop(const QSize& canvas) const {
    switch (mode) {
    case BackgroundMode::TransparencyBrightChecker: return {kBrightA, kBrightB, checkerSquare(canvas)};
    case BackgroundMode::TransparencyDarkChecker: return {kDarkA, kDarkB, checkerSquare(canvas)};
    default: break;
    }
    const QRgb flat = paperColor().rgb();
    return {flat, flat, 0};
}

QString backgroundModeKey(BackgroundMode mode) {
    return QString::fromLatin1(kNames[static_cast<std::size_t>(mode)].key);
}

std::optional<BackgroundMode> backgroundModeFromKey(const QString& key) {
    for (const ModeNames& n : kNames)
        if (key == QLatin1String(n.key))
            return n.mode;
    return std::nullopt;
}

QString backgroundModeLabel(BackgroundMode mode) {
    return QString::fromLatin1(kNames[static_cast<std::size_t>(mode)].label);
}

}
