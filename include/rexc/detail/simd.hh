#pragma once

// Internal target selection shared by the scanners and match plans.
#if defined(__SSE2__) && !defined(REXC_DISABLE_SIMD)
#include <emmintrin.h>
#define REXC_DETAIL_SSE2
#endif

#if defined(__aarch64__) && defined(__ARM_NEON) && defined(__AARCH64EL__) && \
    !defined(REXC_DISABLE_SIMD)
#include <arm_neon.h>
#define REXC_DETAIL_NEON
#elif defined(__wasm_simd128__) && !defined(REXC_DISABLE_SIMD)
#include <wasm_simd128.h>
#define REXC_DETAIL_WASM
#elif defined(__SSSE3__) && !defined(REXC_DISABLE_SIMD)
#include <immintrin.h>
#define REXC_DETAIL_SSSE3
#ifdef __AVX2__
#define REXC_DETAIL_AVX2
#endif
#endif
