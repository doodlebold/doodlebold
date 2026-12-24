#pragma once

#include "core/layers/BlendMode.h"

#include <QByteArray>
#include <QImage>
#include <QMargins>
#include <QPoint>
#include <QRgb>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>

namespace doodlebold {

// A Pattern Overlay's picture, kept with the canvas, so it looks the same on a computer whose Resources don't have the picture.
struct PatternPicture {
    // The longest side kept, in pixels: what an import into Resources keeps (BrushResourceLibrary::kMaxImportSide), so every picture
    // that can be chosen fits as it is, and one takes at most 4 MiB.
    static constexpr int kMaxSide = 1024;

    QString name;  // shown in the dialog; the picture alone tells two apart
    QImage image;  // Format_RGBA8888: not premultiplied, so a PNG of it in a file gives back the very same pixels, and so the same id
    QByteArray id;  // SHA-256 of its size and pixels, in hex

    // Null for a null picture; one with a longer side is scaled down to kMaxSide.
    static std::shared_ptr<const PatternPicture> make(const QString& name, const QImage& image);
};

// Layer Styles: what is drawn round, on and under a layer's paint, from the paint's shape. Whole numbers in the units the dialog
// shows: %, degrees, and pixels at full size. A style switched off keeps its settings. The start values, ranges and choices are the
// approved design's (2026-12-23). docs/brush-engine/layer-styles.md says what each named value is for.
struct LayerStyles {
    static constexpr int kMostPercent = 100;
    static constexpr int kMostAngle = 180;        // degrees either way, counterclockwise from the right: where the light comes from
    static constexpr int kMostAltitude = 90;      // degrees above the canvas
    static constexpr int kMostDistance = 60;      // px a shadow falls
    static constexpr int kMostSize = 60;          // px a soft edge or a bevel reaches
    static constexpr int kLeastStroke = 1, kMostStroke = 40;           // px
    static constexpr int kLeastDepth = 1, kMostDepth = 500;            // %; 100: a slope of 45 degrees
    static constexpr int kMostSoften = 16;                             // px
    static constexpr int kLeastPatternScale = 10, kMostPatternScale = 500;  // %
    static constexpr int kMostPatternOffset = 1 << 20;  // px either way: past any canvas and its moves, and exact as a float
    static constexpr int kDefaultLight = 120;     // degrees: from the top left, where the light in a picture is mostly drawn from

    struct Paint {
        BlendMode mode = BlendMode::Normal;
        QRgb colour = 0xff000000;  // opaque
        int opacity = kMostPercent;
        bool operator==(const Paint&) const = default;
    };
    // Where the light comes from. With `global`, `angle` is the canvas's (DocumentState::globalLight), kept here too, so drawing, caches
    // and frames need nothing but the layer; layer_ops writes it again when the canvas's changes.
    struct Light {
        bool global = true;
        int angle = kDefaultLight;
        bool operator==(const Light&) const = default;
    };
    struct Shadow {
        bool on = false;
        Paint paint;
        Light light;
        int distance = 0;
        int spread = 0;  // % of `size` that is solid; the dialog's Choke for an inner one
        int size = 0;
        bool operator==(const Shadow&) const = default;
    };
    enum class GlowSource : std::uint8_t {
        Edge,
        Center
    };
    struct Glow {
        bool on = false;
        Paint paint;
        int spread = 0;
        int size = 0;
        GlowSource source = GlowSource::Edge;  // an inner glow's
        bool operator==(const Glow&) const = default;
    };
    enum class StrokePosition : std::uint8_t {
        Outside,
        Inside,
        Center
    };
    struct Stroke {
        bool on = false;
        Paint paint{BlendMode::Normal, 0xffffffff, kMostPercent};
        int size = 4;
        StrokePosition position = StrokePosition::Outside;
        bool operator==(const Stroke&) const = default;
    };
    struct Pattern {
        bool on = false;
        BlendMode mode = BlendMode::Multiply;
        int opacity = 60;
        std::shared_ptr<const PatternPicture> picture;  // null: none chosen, and nothing is drawn
        int scale = 100;
        QPoint offset;  // px from the canvas's top-left corner: how far the layer has been moved since it got the pattern
        bool operator==(const Pattern& o) const;
    };
    enum class BevelStyle : std::uint8_t {
        Outer,
        Inner,
        Emboss,
        PillowEmboss,
        StrokeEmboss
    };
    enum class BevelTechnique : std::uint8_t {
        Smooth,
        ChiselHard,
        ChiselSoft
    };
    struct Bevel {
        bool on = false;
        BevelStyle style = BevelStyle::Inner;
        BevelTechnique technique = BevelTechnique::Smooth;
        int depth = 100;
        bool down = false;  // Direction: Down
        int size = 14;
        int soften = 0;
        Light light;
        int altitude = 30;
        Paint highlight{BlendMode::Screen, 0xffffffff, 75};
        Paint shade{BlendMode::Multiply, 0xff000000, 75};
        bool operator==(const Bevel&) const = default;
    };

    Shadow dropShadow{false, {BlendMode::Multiply, 0xff000000, 55}, {}, 10, 0, 10};
    Glow outerGlow{false, {BlendMode::Screen, 0xffffffbe, 75}, 10, 20, GlowSource::Edge};
    Pattern pattern;
    Glow innerGlow{false, {BlendMode::Screen, 0xffffffbe, 60}, 0, 14, GlowSource::Edge};
    Shadow innerShadow{false, {BlendMode::Multiply, 0xff000000, 50}, {}, 8, 0, 10};
    Stroke stroke;
    Bevel bevel;

    bool operator==(const LayerStyles&) const = default;

    // Whether anything is drawn: a style that is on and can show.
    bool shows() const;
    static int wholeTurns(int angle);  // the same direction, within kMostAngle
    bool usesGlobalLight() const { return dropShadow.light.global || innerShadow.light.global || bevel.light.global; }
    void setGlobalLight(int angle);
    // Every value brought into its range, angles to whole turns, colours to opaque, Pass Through to Normal.
    LayerStyles clamped() const;
    // For the canvas flipped, turned, or made another size: the light turns with the picture, and what is measured in px grows with it.
    void turnLight(const std::function<int(int)>& turned);
    LayerStyles scaled(double across, double down) const;
    // With the styles that `to` has otherwise than `from` taken from `to`, each whole, and the others as here: for several layers given
    // what the dialog changed. A pattern stays where this layer has it.
    LayerStyles withChanges(const LayerStyles& from, const LayerStyles& to) const;
    // How far from a changed pixel of paint what is drawn can change, px on each side.
    QMargins reach() const;
};

// Where a shadow falls from what casts it, whole px at full size.
QPoint shadowOffset(const LayerStyles::Shadow& shadow);

// A layer's styles, or none. Copies share them, so an undo step or a copied layer costs a pointer; two are equal when their values
// are, for a file read back must equal the canvas it was written from. They are kept clamped (LayerStyles::clamped), whatever made them:
// a file's reader drops a value out of its range, so a layer holding one could never be saved.
class LayerStylesRef {
public:
    LayerStylesRef() = default;
    LayerStylesRef(const LayerStyles& styles)
        : m_styles(std::make_shared<const LayerStyles>(styles.clamped())), m_shows(m_styles->shows()) {}

    explicit operator bool() const { return bool(m_styles); }
    const LayerStyles* operator->() const { return m_styles.get(); }
    const LayerStyles& operator*() const { return *m_styles; }
    // Whether the layer has styles and any of them is drawn. Kept, for the compositor asks it of every layer in every tile.
    bool shows() const { return m_shows; }
    bool operator==(const LayerStylesRef& o) const {
        return m_styles == o.m_styles || (m_styles && o.m_styles && *m_styles == *o.m_styles);
    }

private:
    std::shared_ptr<const LayerStyles> m_styles;
    bool m_shows = false;
};

}
