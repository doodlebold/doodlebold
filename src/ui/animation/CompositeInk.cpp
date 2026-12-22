#include "ui/animation/CompositeInk.h"

#include <QFontMetricsF>
#include <QIcon>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace doodlebold::composite_ink {

namespace {

using Token = Theme::Token;

// The contrast white needs on a composite's colour to be what is written there. WCAG asks 4.5 of small text and 3 of large or bold
// text and of icons. White titles were asked for (feedback), and at 4.5 no label colour would have one: at 3 Red (3.83) and Blue
// (3.96) do, and the dark ink on the others keeps 6 and more.
constexpr double kLeastWhiteContrast = 3.0;
// The contrast text needs, WCAG's for any size: a composite's name on the title bar.
constexpr double kLeastNameContrast = 4.5;
// How much of the text colour is mixed into a composite's colour where its name is written on a dark surface, the canvas's title.
// Plain, Red had a contrast of 4.29 and Blue of 4.15 on it, under kLeastNameContrast; with 12 % they have 4.91 and 4.90, and still
// read as the colours the pill and the timeline have. For all eight labels, so they keep their distances from one another.
constexpr double kTextInName = 0.12;
// How much more is tried at a time for a custom colour too dark at that: fine enough that the name keeps as much of it as it can.
constexpr double kMoreTextInName = 0.02;

// The letters a title has to fit with: the capitals with the highest accents of the European languages, and what goes furthest below
// the line.
constexpr QStringView kTallestLetters = u"ÅÉÑÖÇgjpqy()[]";
// How much smaller is tried at a time, in points: a third of a pixel at 96 dpi, less than can be told by eye, so a title is never
// noticeably smaller than it could be.
constexpr double kSmallerTitle = 0.25;
// Added to the line's place, in the screen's pixels: where a strip starts half way into a pixel its fill goes to the next one and
// letters to the one before; with it they go to the same, there and at the quarters of a scale of 125 %.
constexpr double kRoundsAsTheFill = 0.125;

// The rows of the screen's pixels the letters take over the line they stand on, and under it.
struct InkRows {
    int above = 0;
    int below = 0;
};

// Read off the letters drawn as the screen has them: hinting moves their edges by up to a pixel from what the font's metrics say.
InkRows inkRows(const QFont& font, qreal ratio) {
    const QString letters = kTallestLetters.toString();
    const QFontMetricsF metrics(font);
    const int line = static_cast<int>(std::ceil(2 * metrics.height() * ratio));  // in the middle, with room both ways
    QImage image(static_cast<int>(std::ceil(metrics.horizontalAdvance(letters) * ratio)), 2 * line, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(ratio);
    image.fill(Qt::transparent);
    {
        QPainter p(&image);
        p.setFont(font);
        p.drawText(QPointF(0, line / ratio), letters);
    }
    InkRows rows;
    for (int y = 0; y < image.height(); ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        if (std::none_of(row, row + image.width(), [](QRgb pixel) { return qAlpha(pixel) > 0; }))
            continue;
        rows.above = std::max(rows.above, line - y);
        rows.below = std::max(rows.below, y + 1 - line);
    }
    return rows;
}

// WCAG 2's relative luminance: each channel made linear as sRGB defines it, then weighed by how bright the eye finds it.
double luminance(const QColor& c) {
    constexpr double kLinearBelow = 0.04045, kLinearSlope = 12.92, kOffset = 0.055, kPower = 2.4;
    constexpr double kRed = 0.2126, kGreen = 0.7152, kBlue = 0.0722;
    const auto linear = [](double v) { return v <= kLinearBelow ? v / kLinearSlope : std::pow((v + kOffset) / (1.0 + kOffset), kPower); };
    return kRed * linear(c.redF()) + kGreen * linear(c.greenF()) + kBlue * linear(c.blueF());
}

// WCAG 2's contrast of two colours, 1 to 21.
double contrast(const QColor& a, const QColor& b) {
    constexpr double kFlare = 0.05;  // the light a screen reflects, in WCAG's formula
    const auto [darker, lighter] = std::minmax({luminance(a), luminance(b)});
    return (lighter + kFlare) / (darker + kFlare);
}

QColor mixed(const QColor& from, const QColor& to, double share) {
    const auto channel = [share](double a, double b) { return static_cast<float>(a + (b - a) * share); };
    return QColor::fromRgbF(channel(from.redF(), to.redF()), channel(from.greenF(), to.greenF()), channel(from.blueF(), to.blueF()));
}

}

QColor dark() {
    return Theme::color(Token::Window);
}

QColor inkOn(const QColor& composite) {
    const QColor white = Theme::color(Token::AccentText);
    return contrast(white, composite) >= kLeastWhiteContrast ? white : dark();
}

QColor nameColour(const QColor& composite) {
    const QColor text = Theme::color(Token::Text), bar = Theme::color(Token::Surface);
    double share = kTextInName;
    while (share < 1.0 && contrast(mixed(composite, text, share), bar) < kLeastNameContrast)
        share += kMoreTextInName;
    return mixed(composite, text, std::min(share, 1.0));
}

TitleFit titleFit(double height, qreal ratio) {
    TitleFit fit{Theme::font(Theme::TextRole::BodyStrong)};
    const int rows = static_cast<int>(height * ratio);
    InkRows ink = inkRows(fit.font, ratio);
    while (ink.above + ink.below > rows && fit.font.pointSizeF() > kSmallerTitle) {
        fit.font.setPointSizeF(fit.font.pointSizeF() - kSmallerTitle);
        ink = inkRows(fit.font, ratio);
    }
    // Whole pixels of the screen from the top, so rounding takes none of the letters' rows out of the strip.
    fit.baseline = (ink.above + (rows - ink.above - ink.below) / 2 + kRoundsAsTheFill) / ratio;
    return fit;
}

QPixmap icon(const QString& name, const QSize& size, qreal ratio, const QColor& ink) {
    QPixmap out = QIcon(QStringLiteral(":/icons/%1.svg").arg(name)).pixmap(size, ratio);
    QPainter p(&out);
    p.setCompositionMode(QPainter::CompositionMode_SourceIn);
    p.fillRect(QRect(QPoint(0, 0), size), ink);
    return out;
}

}
