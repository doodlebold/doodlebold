// Doodlebold's stand-in for musl's <features.h>, which every file in ../math reads before it declares anything.
#pragma once

// glibc has a <features.h> too, which its other headers can't do without, and this file hides it from them.
#ifdef __has_include_next
#if __has_include_next(<features.h>)
#include_next <features.h>
#endif
#endif

// Where the processor has fused multiply-adds, as ARM64 always does, musl takes other steps, which round differently, and leaves a table
// out of log2_data. So this is said here, where the tables read it too.
#undef __FP_FAST_FMA
#define __FP_FAST_FMA 0

#define hidden  // the files are linked into the program, so nothing is exported

// Names of the program's own, as the system's maths library has functions of the same names.
#define pow doodlebold_pow
#define powf doodlebold_powf
#define exp doodlebold_exp
#define expf doodlebold_expf
#define exp2 doodlebold_exp2
#define log2 doodlebold_log2
#define expm1 doodlebold_expm1
#define log1p doodlebold_log1p
#define log2f doodlebold_log2f
#define hypot doodlebold_hypot
#define atan2 doodlebold_atan2
#define erf doodlebold_erf
#define erfc doodlebold_erfc
#define atan doodlebold_atan
#define sin doodlebold_sin
#define cos doodlebold_cos
#define scalbn doodlebold_scalbn
#define __sin doodlebold_sin_kernel
#define __cos doodlebold_cos_kernel
#define __rem_pio2 doodlebold_rem_pio2
#define __rem_pio2_large doodlebold_rem_pio2_large
#define __math_divzero doodlebold_math_divzero
#define __math_divzerof doodlebold_math_divzerof
#define __math_invalid doodlebold_math_invalid
#define __math_invalidf doodlebold_math_invalidf
#define __math_oflow doodlebold_math_oflow
#define __math_oflowf doodlebold_math_oflowf
#define __math_uflow doodlebold_math_uflow
#define __math_uflowf doodlebold_math_uflowf
#define __math_xflow doodlebold_math_xflow
#define __math_xflowf doodlebold_math_xflowf
#define __exp_data doodlebold_exp_data
#define __exp2f_data doodlebold_exp2f_data
#define __pow_log_data doodlebold_pow_log_data
#define __powf_log2_data doodlebold_powf_log2_data
#define __log2_data doodlebold_log2_data
#define __log2f_data doodlebold_log2f_data
