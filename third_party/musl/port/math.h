// Doodlebold's stand-in for <math.h> in the files of ../math. The system's own is left out because MinGW's and Visual C++'s
// define some of these functions in the header itself, which would clash with the names features.h gives them.
#pragma once

#include <features.h>  // not "features.h": the search for the system's own would then find this folder's again

// On x86-64 and ARM64 the compiler works in the type it is given. Said here so that no header of the system decides it.
typedef float float_t;
typedef double double_t;

#undef INFINITY  // in C23, <float.h> defines it too
#define INFINITY ((float)(1e300 * 1e300))
#define isnan(x) ((x) != (x))

// From the system: the IEEE 754 standard leaves one right answer for each, so every system gives the same.
double sqrt(double);
double fabs(double);
double floor(double);

double pow(double, double);
float powf(float, float);
double exp(double);
float expf(float);
double exp2(double);
double log2(double);
float log2f(float);
double expm1(double);
double log1p(double);
double hypot(double, double);
double atan2(double, double);
double erf(double);
double erfc(double);
double atan(double);
double sin(double);
double cos(double);
double scalbn(double, int);
