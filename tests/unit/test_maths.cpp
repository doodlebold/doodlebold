#include "core/util/Maths.h"

#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <cstdint>
#include <random>

using namespace doodlebold;

namespace {

constexpr int kInputs = 100000;  // of each function: 20 ms in all, and enough that a change to one of its steps shows
constexpr int kRandomBits = 64, kDoubleBits = 53;  // what the generator gives, and a double's mantissa holds

// The same numbers everywhere: the standard says what mt19937_64 gives, but leaves std::uniform_real_distribution to the library.
class Inputs {
public:
    double between(double low, double high) {
        return low + (high - low) * std::ldexp(static_cast<double>(m_random() >> (kRandomBits - kDoubleBits)), -kDoubleBits);
    }

private:
    std::mt19937_64 m_random;
};

// FNV-1a over the bits of every result.
class Fingerprint {
public:
    void add(double v) { add(std::bit_cast<std::uint64_t>(v)); }
    void add(float v) { add(std::uint64_t{std::bit_cast<std::uint32_t>(v)}); }
    std::uint64_t value() const { return m_hash; }

private:
    void add(std::uint64_t bits) {
        constexpr std::uint64_t kFnvPrime = 0x100000001b3;
        m_hash = (m_hash ^ bits) * kFnvPrime;
    }
    std::uint64_t m_hash = 0xcbf29ce484222325;  // FNV-1a's start
};

// The fingerprint of `function` over kInputs values from low to high.
template <class Real, class Function> std::uint64_t over(double low, double high, Function function) {
    Inputs inputs;
    Fingerprint print;
    for (int i = 0; i < kInputs; ++i)
        print.add(function(static_cast<Real>(inputs.between(low, high))));
    return print.value();
}

template <class Real, class Function> std::uint64_t over(double low, double high, double low2, double high2, Function function) {
    Inputs inputs;
    Fingerprint print;
    for (int i = 0; i < kInputs; ++i) {
        const Real a = static_cast<Real>(inputs.between(low, high));
        const Real b = static_cast<Real>(inputs.between(low2, high2));
        print.add(function(a, b));
    }
    return print.value();
}

// The ranges are the painting code's: shares and paint from 0 to 1, densities to 12 and past it, angles, pixels.
#define GIVES(...) [](auto... x) { return __VA_ARGS__(x...); }

}

// A brush-pixel case that differs on one system says only that something did. These say which function.
TEST(Maths, EveryFunctionGivesTheSameBitsOnEverySystem) {
    EXPECT_EQ((over<double>(0, 1, -4, 9, GIVES(maths::pow))), 0x60a21d58c149b539u);
    EXPECT_EQ((over<float>(0, 1, -4, 9, GIVES(maths::pow))), 0x6a503faf6f2f2165u);
    EXPECT_EQ((over<double>(-40, 4, GIVES(maths::exp))), 0x012ca5f99f653248u);
    EXPECT_EQ((over<float>(-40, 4, GIVES(maths::exp))), 0x8152d8bbd97ff97fu);
    EXPECT_EQ((over<double>(-4, 14, GIVES(maths::exp2))), 0x352c1e0fcb8ba903u);
    EXPECT_EQ((over<double>(0, 5000, GIVES(maths::log2))), 0x1207c64fbd22c585u);
    EXPECT_EQ((over<float>(0, 5000, GIVES(maths::log2))), 0x97b45fc88d743bf4u);
    EXPECT_EQ((over<double>(-40, 4, GIVES(maths::expm1))), 0xdfb40473bf38b649u);
    EXPECT_EQ((over<float>(-40, 4, GIVES(maths::expm1))), 0xfa4087ee22e5a335u);
    EXPECT_EQ((over<double>(-1, 1, GIVES(maths::log1p))), 0x220e1072c0e2d679u);
    EXPECT_EQ((over<float>(-1, 1, GIVES(maths::log1p))), 0x94d4c6ae26741ecfu);
    EXPECT_EQ((over<double>(-5000, 5000, -5000, 5000, GIVES(maths::hypot))), 0x5879133cffcac9dcu);
    EXPECT_EQ((over<float>(-5000, 5000, -5000, 5000, GIVES(maths::hypot))), 0x54c84d50a58f3c62u);
    EXPECT_EQ((over<double>(-50, 50, -50, 50, GIVES(maths::atan2))), 0xa691c8204a9153abu);
    EXPECT_EQ((over<double>(-10, 10, GIVES(maths::sin))), 0xcb782d0d14fcf754u);
    EXPECT_EQ((over<double>(-10, 10, GIVES(maths::cos))), 0x43471532fca4f180u);
    EXPECT_EQ((over<double>(-6, 6, GIVES(maths::erfc))), 0xcc1b09a839603daeu);
}

// What the painting code meets at the ends of its settings.
TEST(Maths, TheEndsAreExact) {
    EXPECT_EQ(maths::pow(0.0, 0.0), 1.0);
    EXPECT_EQ(maths::pow(0.0f, 2.5f), 0.0f);
    EXPECT_EQ(maths::pow(1.0, 1e300), 1.0);
    EXPECT_EQ(maths::expm1(0.0f), 0.0f);
    EXPECT_EQ(maths::expm1(-1e30), -1.0);
    EXPECT_TRUE(std::isinf(maths::log1p(-1.0f)));
    EXPECT_EQ(maths::log2(0.25f), -2.0f);
    EXPECT_EQ(maths::hypot(3.0f, -4.0f), 5.0f);
    EXPECT_EQ(maths::hypot(0.0, 0.0), 0.0);
    EXPECT_EQ(maths::atan2(0.0, 0.0), 0.0);
    EXPECT_TRUE(std::isnan(maths::pow(-1.0, 0.5)));
}
