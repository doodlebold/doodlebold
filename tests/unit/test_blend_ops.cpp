#include "core/layers/BlendOps.h"
#include "core/layers/Compositor.h"

#include <gtest/gtest.h>

#include <QString>

#include <array>
#include <cmath>
#include <string>

using namespace doodlebold;

// Each mode against the reference's measured greys (docs/brush-engine/blend-ops.md): one solid grey layer over one grey backdrop,
// and the same greys over a half-transparent backdrop. The expected values are 8-bit levels read off the reference's cards, which
// were made from the same greys; each result may be one level off, as the cards round to 8 bits.

namespace {

// Levels a result may differ from the reference's 8-bit card by.
constexpr int kCardTolerance = 1;
// The five backdrop greys and three layer greys the cards are sampled at, and the alpha "half" stands for on them.
constexpr std::array<int, 5> kBackdrops = {0, 64, 128, 192, 255};
constexpr std::array<int, 3> kLayers = {0, 128, 255};
constexpr int kHalfAlpha = 128;
// Card 5: a layer of this grey over a backdrop of that grey.
constexpr int kCardFiveLayer = 128;
constexpr int kCardFiveBackdrop = 64;
// The lightness the colour modes keep (W3C Compositing and Blending Level 1, 10.2).
constexpr float kLumaRed = 0.3f, kLumaGreen = 0.59f, kLumaBlue = 0.11f;

struct Grey {
    int colour, alpha;
};

// A premultiplied float pixel of 8-bit grey and alpha.
std::array<float, 4> pixel(Grey g) {
    const float a = static_cast<float>(g.alpha) / 255.0f, c = static_cast<float>(g.colour) / 255.0f * a;
    return {c, c, c, a};
}

// The red channel's straight colour, in 8-bit levels, of `layer` blended onto `backdrop`.
int blendGrey(BlendMode mode, Grey backdrop, Grey layer, float opacity = 1.0f) {
    std::array<float, 4> dst = pixel(backdrop);
    const std::array<float, 4> src = pixel(layer);
    blend::blendSpan(mode, src.data(), opacity, dst.data(), 1);
    return dst[3] > 0.0f ? static_cast<int>(std::lround(dst[0] / dst[3] * 255.0f)) : 0;
}

struct ModeCard {
    BlendMode mode;
    // The result over backdrop 0, 64, 128, 192 and 255, for a solid layer of 0, of 128 and of 255.
    std::array<std::array<int, 5>, 3> grey{};
    // Card 5: a solid layer over a backdrop at half alpha, both at half alpha, and a half-alpha layer over a solid backdrop.
    std::array<int, 3> overClear{};
};

constexpr std::array<int, 5> kSame = {0, 64, 128, 192, 255};
constexpr std::array<int, 5> kBlack = {0, 0, 0, 0, 0};
constexpr std::array<int, 5> kWhite = {255, 255, 255, 255, 255};
constexpr std::array<int, 5> kMid = {128, 128, 128, 128, 128};

using enum BlendMode;
const ModeCard kCards[] = {
    {Normal, {{kBlack, kMid, kWhite}}, {{128, 107, 96}}},
    {Multiply, {{kBlack, {0, 32, 64, 96, 128}, kSame}}, {{80, 75, 48}}},
    {Darken, {{kBlack, {0, 64, 128, 128, 128}, kSame}}, {{96, 85, 64}}},
    {DarkerColor, {{kBlack, {0, 64, 128, 128, 128}, kSame}}, {{96, 85, 64}}},
    {Deepen, {{kBlack, {0, 0, 1, 65, 128}, kSame}}, {{64, 43, 0}}},
    {Burn, {{{0, 0, 0, 0, 255}, {0, 0, 2, 129, 255}, kSame}}, {{64, 43, 0}}},
    {LinearBurn, {{kBlack, {0, 0, 1, 65, 128}, kSame}}, {{64, 64, 32}}},
    {ColorBurn, {{{0, 0, 0, 0, 255}, {0, 0, 2, 129, 255}, kSame}}, {{64, 64, 32}}},
    {Screen, {{kSame, {128, 160, 192, 224, 255}, kWhite}}, {{144, 117, 112}}},
    {Lighten, {{kSame, {128, 128, 128, 192, 255}, kWhite}}, {{128, 107, 96}}},
    {LighterColor, {{kSame, {128, 128, 128, 192, 255}, kWhite}}, {{128, 107, 96}}},
    {Brighten, {{kSame, {128, 192, 255, 255, 255}, kWhite}}, {{160, 128, 128}}},
    {Dodge, {{kSame, {0, 128, 255, 255, 255}, {0, 255, 255, 255, 255}}}, {{128, 100, 86}}},
    {LinearDodge, {{kSame, {128, 192, 255, 255, 255}, kWhite}}, {{160, 128, 128}}},
    {ColorDodge, {{kSame, {0, 128, 255, 255, 255}, {0, 255, 255, 255, 255}}}, {{128, 107, 96}}},
    {Overlay, {{{0, 0, 1, 129, 255}, kSame, {0, 128, 255, 255, 255}}}, {{96, 85, 64}}},
    {SoftLight, {{{0, 16, 64, 145, 255}, kSame, {0, 128, 181, 221, 255}}}, {{96, 85, 64}}},
    {HardLight, {{kBlack, {1, 65, 128, 192, 255}, kWhite}}, {{96, 86, 64}}},
    {PinLight, {{kBlack, {1, 64, 128, 192, 255}, kWhite}}, {{96, 85, 64}}},
    {DeepenBrighten, {{kBlack, {1, 65, 129, 193, 255}, kWhite}}, {{96, 86, 64}}},
    {BurnDodge, {{kBlack, {0, 64, 128, 193, 255}, kWhite}}, {{96, 85, 64}}},
    {HardMix, {{{0, 0, 0, 0, 255}, {0, 0, 255, 255, 255}, {0, 255, 255, 255, 255}}}, {{64, 43, 0}}},
    {LinearLight, {{kBlack, {1, 65, 129, 193, 255}, kWhite}}, {{96, 86, 64}}},
    {VividLight, {{kBlack, {0, 64, 128, 193, 255}, kWhite}}, {{96, 85, 64}}},
    {HardMixShape, {{{0, 0, 0, 0, 255}, {0, 0, 255, 255, 255}, {0, 255, 255, 255, 255}}}, {{64, 64, 32}}},
    {Difference, {{kSame, {128, 64, 0, 64, 127}, {255, 191, 127, 63, 0}}}, {{96, 43, 0}}},
    {DifferenceShape, {{kSame, {128, 64, 0, 64, 127}, {255, 191, 127, 63, 0}}}, {{96, 85, 64}}},
    {Exclude, {{kSame, {128, 128, 127, 127, 127}, {255, 191, 127, 63, 0}}}, {{128, 107, 96}}},
    {Subtract, {{kSame, {0, 0, 0, 64, 127}, kBlack}}, {{64, 64, 32}}},
    {Divide, {{{0, 255, 255, 255, 255}, {0, 127, 255, 255, 255}, kSame}}, {{128, 107, 96}}},
    {Hue, {{kSame, kSame, kSame}}, {{96, 85, 64}}},
    {Saturation, {{kSame, kSame, kSame}}, {{96, 85, 64}}},
    {Color, {{kSame, kSame, kSame}}, {{96, 85, 64}}},
    {Luminosity, {{kBlack, kMid, kWhite}}, {{128, 107, 96}}},
};

class BlendCard : public testing::TestWithParam<ModeCard> {};

std::string modeKey(const testing::TestParamInfo<ModeCard>& info) {
    return blendModeInfo(info.param.mode).key;
}

}

TEST_P(BlendCard, GreyMatchesTheCard) {
    const ModeCard& card = GetParam();
    for (std::size_t l = 0; l < kLayers.size(); ++l)
        for (std::size_t b = 0; b < kBackdrops.size(); ++b)
            EXPECT_NEAR(blendGrey(card.mode, {kBackdrops[b], 255}, {kLayers[l], 255}), card.grey[l][b], kCardTolerance)
                << "layer " << kLayers[l] << " over backdrop " << kBackdrops[b];
}

TEST_P(BlendCard, ClearBackdropMatchesTheCard) {
    const ModeCard& card = GetParam();
    const int got[3] = {blendGrey(card.mode, {kCardFiveBackdrop, kHalfAlpha}, {kCardFiveLayer, 255}),
                        blendGrey(card.mode, {kCardFiveBackdrop, kHalfAlpha}, {kCardFiveLayer, kHalfAlpha}),
                        blendGrey(card.mode, {kCardFiveBackdrop, 255}, {kCardFiveLayer, kHalfAlpha})};
    for (int i = 0; i < 3; ++i)
        EXPECT_NEAR(got[i], card.overClear[static_cast<std::size_t>(i)], kCardTolerance) << "case " << i;
}

// Opacity is the layer's alpha by another name: half opacity on a solid pixel is a solid-coloured pixel at half alpha.
TEST_P(BlendCard, OpacityActsAsSolidity) {
    const BlendMode mode = GetParam().mode;
    for (const int layer : kLayers)
        for (const int backdrop : kBackdrops) {
            std::array<float, 4> byOpacity = pixel({backdrop, 255}), byAlpha = byOpacity;
            const std::array<float, 4> solid = pixel({layer, 255}), half = pixel({layer, kHalfAlpha});
            blend::blendSpan(mode, solid.data(), static_cast<float>(kHalfAlpha) / 255.0f, byOpacity.data(), 1);
            blend::blendSpan(mode, half.data(), 1.0f, byAlpha.data(), 1);
            EXPECT_NEAR(byOpacity[0], byAlpha[0], 1e-5f) << layer << " over " << backdrop;
        }
}

INSTANTIATE_TEST_SUITE_P(Modes, BlendCard, testing::ValuesIn(kCards), modeKey);

// The reference's own modes push less where the layer is less solid: a black Deepen layer at half alpha acts as a solid grey 128 one,
// and the clipping to black stays as hard (an even mix would give 64 over backdrop 128).
TEST(BlendOps, DeepenPushesLessWhenSoft) {
    EXPECT_NEAR(blendGrey(Deepen, {128, 255}, {0, kHalfAlpha}), blendGrey(Deepen, {128, 255}, {kHalfAlpha, 255}), kCardTolerance);
    EXPECT_NEAR(blendGrey(DeepenBrighten, {128, 255}, {0, kHalfAlpha}), 0, kCardTolerance);
    EXPECT_NEAR(blendGrey(Brighten, {192, 255}, {128, kHalfAlpha}), 255, kCardTolerance);
}

// Their even-mixing twins mix the backdrop and the full result by the layer's alpha.
TEST(BlendOps, LinearBurnMixesEvenly) {
    EXPECT_NEAR(blendGrey(LinearBurn, {128, 255}, {0, kHalfAlpha}), 64, kCardTolerance);
    EXPECT_NEAR(blendGrey(LinearDodge, {192, 255}, {128, kHalfAlpha}), 224, kCardTolerance);
}

// A partly solid Hard Mix layer ramps through the step instead of jumping: halfway through it at half alpha.
TEST(BlendOps, HardMixRampsWhenSoft) {
    EXPECT_NEAR(blendGrey(HardMix, {100, 255}, {128, kHalfAlpha}), 73, kCardTolerance);
    EXPECT_EQ(blendGrey(HardMix, {128, 255}, {127, 255}), 255);  // adds up to white, layer below mid-grey
    EXPECT_EQ(blendGrey(HardMix, {127, 255}, {128, 255}), 0);    // adds up to white, layer from mid-grey up
}

// A grey has no hue: the reference's Hue takes it as red, at the backdrop's saturation and lightness.
TEST(BlendOps, HueOfGreyIsRed) {
    std::array<float, 4> dst = {40.0f / 255, 180.0f / 255, 170.0f / 255, 1.0f};
    const std::array<float, 4> grey = pixel({128, 255});
    const float lightness = kLumaRed * dst[0] + kLumaGreen * dst[1] + kLumaBlue * dst[2];
    blend::blendSpan(Hue, grey.data(), 1.0f, dst.data(), 1);
    EXPECT_GT(dst[0], dst[1]);
    EXPECT_FLOAT_EQ(dst[1], dst[2]);
    EXPECT_NEAR(kLumaRed * dst[0] + kLumaGreen * dst[1] + kLumaBlue * dst[2], lightness, 1e-5f);
}

// Darker Color takes one whole colour, never a mix of channels: here the layer's, which is darker though its red is higher.
TEST(BlendOps, DarkerColorTakesWholeColour) {
    std::array<float, 4> dst = {0.1f, 0.9f, 0.1f, 1.0f};
    const std::array<float, 4> src = {0.5f, 0.2f, 0.2f, 1.0f};
    blend::blendSpan(DarkerColor, src.data(), 1.0f, dst.data(), 1);
    EXPECT_FLOAT_EQ(dst[0], 0.5f);
    EXPECT_FLOAT_EQ(dst[1], 0.2f);
}

// Only the modes that push less take a mask other than as alpha.
TEST(BlendOps, MaskIsAlphaForMixingModes) {
    EXPECT_TRUE(blend::coverageActsAsAlpha(Normal));
    EXPECT_TRUE(blend::coverageActsAsAlpha(Overlay));
    EXPECT_TRUE(blend::coverageActsAsAlpha(LinearDodge));
    EXPECT_FALSE(blend::coverageActsAsAlpha(Brighten));
    EXPECT_FALSE(blend::coverageActsAsAlpha(HardMix));
}

// A covered blend mixes the finished result with the backdrop: half coverage of Brighten is halfway to its full result, not the
// result of a half-solid layer.
TEST(BlendOps, CoverageMixesTheResult) {
    std::array<float, 4> covered = pixel({192, 255});
    const std::array<float, 4> src = pixel({128, 255});
    const float half = 0.5f;
    blend::blendSpanCovered(Brighten, src.data(), 1.0f, &half, covered.data(), 1);
    EXPECT_NEAR(covered[0] * 255.0f, (192.0f + 255.0f) / 2.0f, 0.5f);
}

// A clipped layer blends with its base's own colour, as if the base were solid, and keeps the base's alpha.
TEST(BlendOps, ClipBlendsWithBaseColour) {
    std::array<float, 4> base = pixel({192, kHalfAlpha});
    std::array<float, 4> solid = pixel({192, 255});
    const std::array<float, 4> src = pixel({64, 255});
    blend::clipSpan(Overlay, src.data(), 1.0f, nullptr, base.data(), 1);
    blend::blendSpan(Overlay, src.data(), 1.0f, solid.data(), 1);
    EXPECT_FLOAT_EQ(base[3], static_cast<float>(kHalfAlpha) / 255.0f);
    EXPECT_NEAR(base[0] / base[3], solid[0], 1e-6f);
}

TEST(BlendOps, CrossFadeByOpacityAndMask) {
    const std::array<float, 4> before = {0.0f, 0.0f, 0.0f, 0.0f};
    std::array<float, 4> after = {0.8f, 0.4f, 0.2f, 1.0f};
    const float coverage = 0.5f;
    blend::crossFade(before.data(), &coverage, 0.5f, after.data(), 1);
    EXPECT_FLOAT_EQ(after[0], 0.2f);
    EXPECT_FLOAT_EQ(after[3], 0.25f);
}
