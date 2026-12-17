#pragma once

#include <QString>

#include <cstdint>
#include <optional>
#include <vector>

namespace doodlebold {

// The modes a layer can have. Files store blendModeInfo().key, so the numbers are only seen by this program. BlendOps draws them.
enum class BlendMode : std::uint8_t {
    PassThrough,      // folders only; the folder's layers blend directly with what lies below the folder
    Normal,           // the layer's colours cover what lies below
    // Darkening
    Multiply,         // darkens, like laying coloured glass over the picture
    Darken,           // keeps the darker of the two colours, channel by channel
    DarkerColor,      // keeps whichever whole colour is darker
    Deepen,           // darkens strongly, more where the layer is more solid
    Burn,             // darkens with more contrast, more where the layer is more solid
    LinearBurn,       // darkens strongly by an even amount
    ColorBurn,        // darkens with more contrast
    // Lightening
    Screen,           // lightens, like projecting two pictures onto one wall
    Lighten,          // keeps the lighter of the two colours, channel by channel
    LighterColor,     // keeps whichever whole colour is lighter
    Brighten,         // lightens strongly, more where the layer is more solid
    Dodge,            // lightens with a glow, more where the layer is more solid
    LinearDodge,      // lightens strongly by an even amount
    ColorDodge,       // lightens with a glow
    // Contrast
    Overlay,          // adds contrast, following the picture below
    SoftLight,        // adds gentle contrast, like a soft spotlight
    HardLight,        // adds strong contrast, following the layer
    PinLight,         // replaces only colours much lighter or darker than the layer
    DeepenBrighten,   // dark colours deepen and light colours brighten, more where the layer is more solid
    BurnDodge,        // dark colours burn and light colours dodge, more where the layer is more solid
    HardMix,          // reduces the result to flat, poster-like colours, more where the layer is more solid
    LinearLight,      // dark colours deepen and light colours brighten, by an even amount
    VividLight,       // dark colours burn and light colours dodge
    HardMixShape,     // reduces the result to flat, poster-like colours
    // Comparison
    Difference,       // shows how far apart the colours are, more where the layer is more solid
    DifferenceShape,  // shows how far apart the colours are
    Exclude,          // like Difference, with less contrast
    Subtract,         // takes the layer's colour away from the picture below
    Divide,           // divides the picture below by the layer's colour
    // Colour
    Hue,              // takes the layer's hue and keeps the rest from below
    Saturation,       // takes the layer's saturation and keeps the rest from below
    Color,            // takes the layer's hue and saturation and keeps the brightness from below
    Luminosity,       // takes the layer's brightness and keeps the colour from below
};

constexpr int kBlendModeCount = 35;

struct BlendModeInfo {
    BlendMode mode;
    const char* key;       // the name files store for this mode; it never changes
    const char* uiName;    // the label in the layer panel
    const char* psdKey;    // 4-character PSD blend key written for this mode
};

const BlendModeInfo& blendModeInfo(BlendMode m);
QString blendModeName(BlendMode m);
// The layer panel's list of modes; an empty entry is a separator.
const std::vector<std::optional<BlendMode>>& blendModeMenuOrder();
std::optional<BlendMode> blendModeFromKey(const QString& key);

}
