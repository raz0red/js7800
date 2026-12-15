/* Fixed-point primitives shared by the whole engine.
 *
 * The log domain: la_log_t is Q8.24 octaves. One unit is one octave, which is
 * 1200 cents of pitch, a doubling of filter cutoff, or +6.02 dB of gain. A
 * single exp2 converts any of them to the linear domain.
 */
#ifndef LA_FIXED_H
#define LA_FIXED_H

#include <stdint.h>
#include "la_config.h"
#include "la_tables.h"

typedef int32_t la_log_t;

#define LA_LOG_ONE    ((la_log_t)1 << 24)
#define LA_LOG_FLOOR  ((la_log_t)(-(16 << 24)))   /* -96 dB: treated as silence */

/* 2^x for x in Q8.24. Saturates at 2^32-1, underflows to 0. ~10 cycles. */
uint32_t la_exp2_u32(la_log_t x);

/* log2 of a Q30 linear value (1<<30 -> 0) in Q8.24; 0 -> LA_LOG_FLOOR. */
la_log_t la_log2_q30(uint32_t v);

/* Linear gain in Q30 for a log gain <= 0 (1.0 -> 1<<30). */
static inline uint32_t la_gain_q30(la_log_t x)
{
    if (x <= LA_LOG_FLOOR) return 0;
    if (x >= (la_log_t)(2 << 24) - 1) return 0x7FFFFFFFu;     /* +12 dB cap keeps int32 ramps sane */
    return la_exp2_u32(x + (30 << 24));
}

LA_INLINE int32_t la_sat16(int32_t x)
{
#ifdef __PI32V2__
    return __builtin_pi32v2_qasl(x, 16) >> 16;
#else
    if (x > 32767) return 32767;
    if (x < -32768) return -32768;
    return x;
#endif
}

static inline int32_t la_clamp_i32(int32_t x, int32_t lo, int32_t hi)
{
    return x < lo ? lo : (x > hi ? hi : x);
}

/* Count trailing zeros of a non-zero word. */
static inline uint32_t la_ctz32(uint32_t v)
{
#if defined(__GNUC__) || defined(__clang__)
    return (uint32_t)__builtin_ctz(v);
#else
    uint32_t n = 0;
    while (!(v & 1u)) { v >>= 1; n++; }
    return n;
#endif
}

/* Exact ((int64_t)s * g) >> 14 and >> 15 for |s| <= 65535 and g >= 0 using
 * 32-bit multiplies only (avoids pi32v2 inline 64-bit multiply near 16-bit loads,
 * Felucca CPU.md). */
LA_INLINE int32_t la_mul_s16_sr14(int32_t s, int32_t g)
{
    int32_t hi = g >> 14, lo = g & 0x3FFF;
    return s * hi + ((s * lo) >> 14);
}

LA_INLINE int32_t la_mul_s17_sr15(int32_t s, int32_t g)
{
    int32_t hi = g >> 15, lo = g & 0x7FFF;
    return s * hi + ((s * lo) >> 15);
}

/* Out-of-line 64-bit multiply-shift helpers on pi32v2 so the 64-bit product is
 * consumed before returning (keeps mul64 isolated from nearby 16-bit loads in
 * control-rate / strike-calibration paths). */
#ifdef __PI32V2__
uint32_t la_umul_sr(uint32_t a, uint32_t b, uint32_t sh);
int32_t  la_smul_sr(int32_t a, int32_t b, uint32_t sh);
int32_t  la_str_loop_mac(int32_t b0, int32_t s0, int32_t b1, int32_t s1);
#else
static inline uint32_t la_umul_sr(uint32_t a, uint32_t b, uint32_t sh)
{
    return (uint32_t)(((uint64_t)a * b) >> sh);
}
static inline int32_t la_smul_sr(int32_t a, int32_t b, uint32_t sh)
{
    return (int32_t)(((int64_t)a * b) >> sh);
}
static inline int32_t la_str_loop_mac(int32_t b0, int32_t s0, int32_t b1, int32_t s1)
{
    return (int32_t)(((int64_t)b0 * s0 + (int64_t)b1 * s1 + (1 << 29)) >> 30);
}
#endif

#endif
