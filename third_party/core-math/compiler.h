// Doodlebold's: what these files need from a compiler, said for Visual C++, which lacks GCC's names for it.
#pragma once

#if defined(_MSC_VER) && !defined(__clang__)
#include <math.h>
#define __attribute__(x)
#define __builtin_expect(x, usual) (x)
#define __builtin_fabsf fabsf
#define __builtin_copysignf copysignf
#elif defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wunknown-pragmas"
#endif
