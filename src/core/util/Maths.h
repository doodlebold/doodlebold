#pragma once

#include <cmath>

// The functions of third_party/musl, by the names its port/features.h gives them.
extern "C" {
double doodlebold_pow(double x, double y);
float doodlebold_powf(float x, float y);
double doodlebold_exp(double x);
float doodlebold_expf(float x);
double doodlebold_exp2(double x);
double doodlebold_log2(double x);
float doodlebold_log2f(float x);
double doodlebold_expm1(double x);
double doodlebold_log1p(double x);
double doodlebold_hypot(double x, double y);
double doodlebold_atan2(double y, double x);
double doodlebold_sin(double x);
double doodlebold_cos(double x);
double doodlebold_erfc(double x);
// third_party/core-math's
float cr_expm1f(float x);
float cr_log1pf(float x);
}

// The painting code calls these in place of <cmath>'s, because every system's maths library rounds its own a little differently,
// and a stroke must paint the same pixels everywhere (tools/README.md, "Why the pixels match to the bit"). What IEEE 754 gives one
// right answer for (sqrt, fmod, remainder, floor, round and the like) stays <cmath>'s. tools/lint_painting_maths.py keeps it so.
namespace doodlebold::maths {

inline double pow(double x, double y) {
    return doodlebold_pow(x, y);
}
inline float pow(float x, float y) {
    return doodlebold_powf(x, y);
}
inline double exp(double x) {
    return doodlebold_exp(x);
}
inline float exp(float x) {
    return doodlebold_expf(x);
}
inline double exp2(double x) {
    return doodlebold_exp2(x);
}
inline double log2(double x) {
    return doodlebold_log2(x);
}
inline float log2(float x) {
    return doodlebold_log2f(x);
}
inline double expm1(double x) {
    return doodlebold_expm1(x);
}
// CORE-MATH's two give the float nearest the true answer for every float, as glibc's do. musl's miss it for 2 % of them and 4 %, and
// its double ones, rounded to float, find it but take textured Pencil and Eraser strokes at 1500 px 30 to 40 % longer.
inline float expm1(float x) {
    return cr_expm1f(x);
}
inline double log1p(double x) {
    return doodlebold_log1p(x);
}
inline float log1p(float x) {
    return cr_log1pf(x);
}
inline double hypot(double x, double y) {
    return doodlebold_hypot(x, y);
}
// A float's square is exact in double, so only the sum, the root and the result round. musl's hypotf rounds the sum to float
// before the root, which moves 8 brush-pixel cases, all of them large Smudge strokes.
inline float hypot(float x, float y) {
    const double a = x, b = y;
    return static_cast<float>(std::sqrt(a * a + b * b));
}
inline double atan2(double y, double x) {
    return doodlebold_atan2(y, x);
}
inline double sin(double x) {
    return doodlebold_sin(x);
}
inline double cos(double x) {
    return doodlebold_cos(x);
}
inline double erfc(double x) {
    return doodlebold_erfc(x);
}

}
