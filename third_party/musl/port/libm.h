// Doodlebold's stand-in for musl's src/internal/libm.h: the parts of it that the files in ../math use, as musl has them, with every
// choice musl leaves to the processor or the compiler taken the same way everywhere.
#pragma once

#include <float.h>
#include <math.h>
#include <stdint.h>

// 0: rounding to a whole number by adding a large constant, not with an instruction only some processors have.
#define TOINT_INTRINSICS 0
// The type is used as it is given (math.h); Visual C++ answers -1, "can't say", under some of its flags.
#undef FLT_EVAL_METHOD
#define FLT_EVAL_METHOD 0

#define WANT_ROUNDING 1
#define WANT_SNAN 0
#define issignalingf_inline(x) 0
#define issignaling_inline(x) 0

#ifdef __GNUC__
#define predict_true(x) __builtin_expect(!!(x), 1)
#define predict_false(x) __builtin_expect(x, 0)
#else
#define predict_true(x) (x)
#define predict_false(x) (x)
#endif

static inline float eval_as_float(float x) { return x; }
static inline double eval_as_double(double x) { return x; }

static inline float fp_barrierf(float x) {
    volatile float y = x;
    return y;
}
static inline double fp_barrier(double x) {
    volatile double y = x;
    return y;
}

// musl computes these for the floating-point exceptions they raise, which nothing in the program reads.
#define fp_force_eval(x) ((void)(x))
#define FORCE_EVAL(x) ((void)(x))

#define asuint(f) ((union{float _f; uint32_t _i;}){f})._i
#define asfloat(i) ((union{uint32_t _i; float _f;}){i})._f
#define asuint64(f) ((union{double _f; uint64_t _i;}){f})._i
#define asdouble(i) ((union{uint64_t _i; double _f;}){i})._f

#define EXTRACT_WORDS(hi,lo,d) do { uint64_t __u = asuint64(d); (hi) = __u >> 32; (lo) = (uint32_t)__u; } while (0)
#define GET_HIGH_WORD(hi,d) do { (hi) = asuint64(d) >> 32; } while (0)
#define GET_LOW_WORD(lo,d) do { (lo) = (uint32_t)asuint64(d); } while (0)
#define INSERT_WORDS(d,hi,lo) do { (d) = asdouble(((uint64_t)(hi)<<32) | (uint32_t)(lo)); } while (0)
#define SET_HIGH_WORD(d,hi) INSERT_WORDS(d, hi, (uint32_t)asuint64(d))
#define SET_LOW_WORD(d,lo) INSERT_WORDS(d, asuint64(d)>>32, lo)
#define GET_FLOAT_WORD(w,d) do { (w) = asuint(d); } while (0)
#define SET_FLOAT_WORD(d,w) do { (d) = asfloat(w); } while (0)

int __rem_pio2_large(double*, double*, int, int, int);
int __rem_pio2(double, double*);
double __sin(double, double, int);
double __cos(double, double);

float __math_xflowf(uint32_t, float);
float __math_uflowf(uint32_t);
float __math_oflowf(uint32_t);
float __math_divzerof(uint32_t);
float __math_invalidf(float);
double __math_xflow(uint32_t, double);
double __math_uflow(uint32_t);
double __math_oflow(uint32_t);
double __math_divzero(uint32_t);
double __math_invalid(double);
