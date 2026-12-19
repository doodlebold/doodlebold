#pragma once

// Tiles of every kind a tile codec must bring back to the bit, each aimed at one of its paths: shared by the Split and Modelled
// codecs' tests (test_split_tile_codec.cpp, test_modelled_tile_codec.cpp), which are built into the unit tests and on their own.

#include "core/raster/Channel.h"
#include "core/raster/TiledImage.h"

#include <QByteArray>
#include <QtGlobal>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

namespace doodlebold::testing::tile_kinds {

constexpr int kSide = Tile::kSize;
constexpr int kPixels = kSide * kSide;
constexpr int kChannels = 4;
constexpr int kAlpha = 3;
constexpr int kLevelStep = 257;
constexpr int kTop = 65535;
constexpr int kTileKinds = 18;

using Values = std::array<std::uint16_t, Tile::kValues>;

inline int envOr(const char* name, int fallback) {
    const QByteArray v = qgetenv(name);
    return v.isEmpty() ? fallback : v.toInt();
}

// A random number below n from the generator's raw output, so a seed gives the same tiles with every standard library.
struct Random {
    std::mt19937 g;
    explicit Random(std::uint32_t seed) : g(seed) {}
    int below(int n) { return int(g() % std::uint32_t(n)); }
};

inline std::uint16_t& at(Values& v, int x, int y, int c) {
    return v[std::size_t((y * kSide + x) * kChannels + c)];
}

inline std::uint16_t premultiplied(int level, int alphaLevel) {
    return std::uint16_t(mulChannel(level * kLevelStep, alphaLevel * kLevelStep));
}

inline void straightPixel(Values& v, int x, int y, int r, int g, int b, int a) {
    at(v, x, y, 0) = premultiplied(r, a);
    at(v, x, y, 1) = premultiplied(g, a);
    at(v, x, y, 2) = premultiplied(b, a);
    at(v, x, y, kAlpha) = std::uint16_t(a * kLevelStep);
}

// A tile of one of the kinds below, each aimed at a path of the codec.
inline Values tileOfKind(int kind, Random& rnd) {
    Values v{};
    const auto each = [&](auto f) {
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x)
                f(x, y);
    };
    switch (kind) {
    case 0:  // 16-bit noise, colour above alpha too: nothing to say, Raw packs smaller
        for (auto& w : v)
            w = std::uint16_t(rnd.below(kTop + 1));
        break;
    case 1:  // premultiplied noise
        each([&](int x, int y) {
            const int a = rnd.below(kTop + 1);
            for (int c = 0; c < kAlpha; ++c)
                at(v, x, y, c) = std::uint16_t(rnd.below(a + 1));
            at(v, x, y, kAlpha) = std::uint16_t(a);
        });
        break;
    case 2:  // a smooth 16-bit gradient with a little noise: what the median predictor is for
        each([&](int x, int y) {
            for (int c = 0; c < kChannels; ++c)
                at(v, x, y, c) = std::uint16_t(std::clamp(x * 700 + y * 300 * (c + 1) + rnd.below(40), 0, kTop));
        });
        break;
    case 3: {  // hard-edged blocks of a few 16-bit colours: palettes
        std::array<std::array<std::uint16_t, kChannels>, 5> colours{};
        for (auto& col : colours)
            for (auto& w : col)
                w = std::uint16_t(rnd.below(kTop + 1));
        each([&](int x, int y) {
            const auto& col = colours[std::size_t(((x / 9) + (y / 7) * 3) % 5)];
            for (int c = 0; c < kChannels; ++c)
                at(v, x, y, c) = col[std::size_t(c)];
        });
        break;
    }
    case 4:  // 8-bit levels, noise
        for (auto& w : v)
            w = std::uint16_t(rnd.below(256) * kLevelStep);
        break;
    case 5:  // 8-bit levels, a gradient, opaque
        each([&](int x, int y) {
            for (int c = 0; c < kAlpha; ++c)
                at(v, x, y, c) = std::uint16_t(((x * 3 + y * (c + 1)) % 256) * kLevelStep);
            at(v, x, y, kAlpha) = kTop;
        });
        break;
    case 6:  // 8-bit levels with one value one off: no longer levels
        for (auto& w : v)
            w = std::uint16_t(rnd.below(256) * kLevelStep);
        v[std::size_t(rnd.below(Tile::kValues))] ^= 1;
        break;
    case 7:  // 8-bit straight colour times 8-bit alpha, as an imported picture with transparency
        each([&](int x, int y) { straightPixel(v, x, y, rnd.below(256), rnd.below(256), rnd.below(256), rnd.below(256)); });
        break;
    case 8: {  // the same with one colour word one off where alpha is whole (so its words are levels): not straight any more
        each([&](int x, int y) { straightPixel(v, x, y, rnd.below(256), rnd.below(256), rnd.below(256), 1 + rnd.below(255)); });
        const int x = rnd.below(kSide), y = rnd.below(kSide);
        straightPixel(v, x, y, rnd.below(256), rnd.below(256), rnd.below(256), 255);
        std::uint16_t& w = at(v, x, y, rnd.below(kAlpha));
        w = std::uint16_t(w == 0 ? 1 : w - 1);
        break;
    }
    case 9:  // mostly clear: a soft blob, colour 0 where alpha is 0
        each([&](int x, int y) {
            const int d2 = (x - 30) * (x - 30) + (y - 34) * (y - 34);
            if (d2 < 400) {
                const int a = kTop - d2 * 150;
                at(v, x, y, 0) = std::uint16_t(a / 2);
                at(v, x, y, 2) = std::uint16_t(a / 3 + rnd.below(3));
                at(v, x, y, kAlpha) = std::uint16_t(a);
            }
        });
        break;
    case 10:  // the same with colour under a clear pixel: clear colour must be coded after all
        each([&](int x, int y) {
            if ((x + y) % 5 == 0) {
                at(v, x, y, 1) = std::uint16_t(rnd.below(kTop));
                at(v, x, y, kAlpha) = std::uint16_t(1 + rnd.below(kTop));
            }
        });
        at(v, 63, 63, 0) = 7;  // under alpha 0
        at(v, 63, 63, kAlpha) = 0;
        break;
    case 11:  // one pixel on an empty tile
        at(v, rnd.below(kSide), rnd.below(kSide), rnd.below(kChannels)) = std::uint16_t(1 + rnd.below(kTop));
        break;
    case 12: {  // flat: one pixel everywhere
        std::array<std::uint16_t, kChannels> p{};
        for (auto& w : p)
            w = std::uint16_t(rnd.below(kTop + 1));
        each([&](int x, int y) { std::memcpy(&at(v, x, y, 0), p.data(), sizeof p); });
        break;
    }
    case 13: {  // each channel from a set of 2 … 300 widely spaced values: palettes up to 256, words past it
        for (int c = 0; c < kChannels; ++c) {
            const int count = 2 + rnd.below(299);
            auto set = std::vector<std::uint16_t>(std::size_t(count));
            for (auto& w : set)
                w = std::uint16_t(rnd.below(kTop + 1));
            each([&](int x, int y) { at(v, x, y, c) = set[std::size_t(rnd.below(count))]; });
        }
        break;
    }
    case 14:  // values next to 0 and 65535: wrapping residuals
        for (auto& w : v)
            w = std::uint16_t(rnd.below(2) ? rnd.below(3) : kTop - rnd.below(3));
        break;
    case 15:  // constant channels beside noisy ones
        each([&](int x, int y) {
            at(v, x, y, 0) = 1234;
            at(v, x, y, 1) = std::uint16_t(rnd.below(kTop + 1));
            at(v, x, y, 2) = 0;
            at(v, x, y, kAlpha) = kTop;
        });
        break;
    case 16:  // every alpha level, straight colour
        each([&](int x, int y) { straightPixel(v, x, y, (x * 4) % 256, (y * 4) % 256, rnd.below(256), (y * kSide + x) % 256); });
        break;
    case 17:  // a checkerboard of 0 and 65535: the largest residuals both ways
        each([&](int x, int y) {
            for (int c = 0; c < kChannels; ++c)
                at(v, x, y, c) = std::uint16_t((x + y + c) % 2 ? kTop : 0);
        });
        break;
    default: break;
    }
    return v;
}

}
