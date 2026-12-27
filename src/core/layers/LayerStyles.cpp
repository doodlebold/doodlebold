#include "core/layers/LayerStyles.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>

#include <algorithm>
#include <cmath>

namespace doodlebold {

namespace {

BlendMode ofLayer(BlendMode mode) {
    return mode == BlendMode::PassThrough ? BlendMode::Normal : mode;
}

int percent(int v) {
    return std::clamp(v, 0, LayerStyles::kMostPercent);
}

LayerStyles::Paint clamped(LayerStyles::Paint p) {
    return {ofLayer(p.mode), p.colour | 0xff000000, percent(p.opacity)};
}

LayerStyles::Shadow clamped(LayerStyles::Shadow s) {
    s.paint = clamped(s.paint);
    s.light.angle = LayerStyles::wholeTurns(s.light.angle);
    s.distance = std::clamp(s.distance, 0, LayerStyles::kMostDistance);
    s.spread = percent(s.spread);
    s.size = std::clamp(s.size, 0, LayerStyles::kMostSize);
    return s;
}

LayerStyles::Glow clamped(LayerStyles::Glow g) {
    g.paint = clamped(g.paint);
    g.spread = percent(g.spread);
    g.size = std::clamp(g.size, 0, LayerStyles::kMostSize);
    return g;
}

}

std::shared_ptr<const PatternPicture> PatternPicture::make(const QString& name, const QImage& image) {
    if (image.isNull())
        return nullptr;
    auto out = std::make_shared<PatternPicture>();
    out->name = name;
    const bool large = std::max(image.width(), image.height()) > kMaxSide;
    out->image = (large ? image.scaled(kMaxSide, kMaxSide, Qt::KeepAspectRatio, Qt::SmoothTransformation) : image)
                     .convertToFormat(QImage::Format_RGBA8888);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray size;
    QDataStream(&size, QIODevice::WriteOnly) << qint32(out->image.width()) << qint32(out->image.height());
    hash.addData(size);
    for (int y = 0; y < out->image.height(); ++y)
        hash.addData(QByteArrayView(out->image.constScanLine(y), qsizetype(out->image.width()) * 4));
    out->id = hash.result().toHex();
    return out;
}

bool LayerStyles::Pattern::operator==(const Pattern& o) const {
    const bool samePicture = picture == o.picture || (picture && o.picture && picture->id == o.picture->id);
    return samePicture && on == o.on && mode == o.mode && opacity == o.opacity && scale == o.scale && offset == o.offset;
}

bool LayerStyles::shows() const {
    const auto drawn = [](const auto& style) { return style.on && style.paint.opacity > 0; };
    return drawn(dropShadow) || drawn(outerGlow) || drawn(innerGlow) || drawn(innerShadow) || drawn(stroke) ||
           (pattern.on && pattern.picture && pattern.opacity > 0) ||
           (bevel.on && bevel.size > 0 && (bevel.highlight.opacity > 0 || bevel.shade.opacity > 0) &&
            (bevel.style != BevelStyle::StrokeEmboss || stroke.on));
}

int LayerStyles::wholeTurns(int angle) {
    constexpr int kTurn = 2 * kMostAngle;
    const int left = angle % kTurn;
    return left > kMostAngle ? left - kTurn : left < -kMostAngle ? left + kTurn : left;
}

void LayerStyles::turnLight(const std::function<int(int)>& turned) {
    for (Light* light : {&dropShadow.light, &innerShadow.light, &bevel.light})
        light->angle = wholeTurns(turned(light->angle));
}

LayerStyles LayerStyles::scaled(double across, double down) const {
    const double even = std::sqrt(across * down);  // a style has one size, so a stretched picture's takes the middle one
    const auto grow = [even](int& px) {
        if (px > 0)  // what showed goes on showing
            px = std::max(1, static_cast<int>(std::lround(std::min(px * even, static_cast<double>(kMostPatternOffset)))));
    };
    LayerStyles s = *this;
    for (int* px : {&s.dropShadow.distance, &s.dropShadow.size, &s.outerGlow.size, &s.innerGlow.size, &s.innerShadow.distance,
                    &s.innerShadow.size, &s.stroke.size, &s.bevel.size, &s.bevel.soften, &s.pattern.scale})
        grow(*px);
    const auto along = [](int px, double by) {
        return static_cast<int>(
            std::lround(std::clamp(px * by, -static_cast<double>(kMostPatternOffset), static_cast<double>(kMostPatternOffset))));
    };
    s.pattern.offset = {along(pattern.offset.x(), across), along(pattern.offset.y(), down)};
    return s.clamped();
}

void LayerStyles::setGlobalLight(int angle) {
    for (Light* light : {&dropShadow.light, &innerShadow.light, &bevel.light})
        if (light->global)
            light->angle = angle;
}

LayerStyles LayerStyles::withChanges(const LayerStyles& from, const LayerStyles& to) const {
    LayerStyles s = *this;
    const auto take = [&](auto style) {
        // Settings tried in a style that was off and is off again turn it off nowhere else.
        const bool shown = (from.*style).on || (to.*style).on;
        if (!(from.*style == to.*style) && (shown || !(s.*style).on))
            s.*style = to.*style;
    };
    take(&LayerStyles::dropShadow);
    take(&LayerStyles::outerGlow);
    take(&LayerStyles::pattern);
    take(&LayerStyles::innerGlow);
    take(&LayerStyles::innerShadow);
    take(&LayerStyles::stroke);
    take(&LayerStyles::bevel);
    s.pattern.offset = pattern.offset;
    return s;
}

LayerStyles LayerStyles::clamped() const {
    LayerStyles s = *this;
    s.dropShadow = doodlebold::clamped(dropShadow);
    s.outerGlow = doodlebold::clamped(outerGlow);
    s.outerGlow.source = GlowSource::Edge;
    s.innerGlow = doodlebold::clamped(innerGlow);
    s.innerShadow = doodlebold::clamped(innerShadow);
    s.stroke.paint = doodlebold::clamped(stroke.paint);
    s.stroke.size = std::clamp(stroke.size, kLeastStroke, kMostStroke);
    s.pattern.mode = ofLayer(pattern.mode);
    s.pattern.opacity = percent(pattern.opacity);
    s.pattern.scale = std::clamp(pattern.scale, kLeastPatternScale, kMostPatternScale);
    s.pattern.offset = {std::clamp(pattern.offset.x(), -kMostPatternOffset, kMostPatternOffset),
                        std::clamp(pattern.offset.y(), -kMostPatternOffset, kMostPatternOffset)};
    s.bevel.depth = std::clamp(bevel.depth, kLeastDepth, kMostDepth);
    s.bevel.size = std::clamp(bevel.size, 0, kMostSize);
    s.bevel.soften = std::clamp(bevel.soften, 0, kMostSoften);
    s.bevel.light.angle = wholeTurns(bevel.light.angle);
    s.bevel.altitude = std::clamp(bevel.altitude, 0, kMostAltitude);
    s.bevel.highlight = doodlebold::clamped(bevel.highlight);
    s.bevel.shade = doodlebold::clamped(bevel.shade);
    return s;
}

}
