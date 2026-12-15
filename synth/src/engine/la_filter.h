/* Trapezoidal (TPT) state-variable low-pass in fixed point.
 *
 * Coefficients are refreshed at control rate from the tan() table indexed by
 * log2(cutoff); the per-sample path is three multiplies and a handful of
 * adds. Signal is Q23 (int32), coefficients Q28, g Q27, k Q28.
 */
#ifndef LA_FILTER_H
#define LA_FILTER_H

#include "la_fixed.h"

typedef struct {
    int32_t ic1;
    int32_t ic2;
} la_svf_t;

typedef struct {
    int32_t a1, a2, a3;      /* Q28 */
} la_svf_coefs_t;

/* cutoff_log2hz: Q8.24 log2 of the cutoff frequency in Hz. res: 0..30. */
static inline void la_svf_set(la_svf_coefs_t *c, la_log_t cutoff_log2hz, uint32_t res)
{
    int32_t t = cutoff_log2hz - LA_TAN_LOG2_MIN_Q24;
    if (t < 0) t = 0;
    uint32_t idx  = (uint32_t)t >> (24 - LA_TAN_STEPS_PER_OCT_BITS);
    int32_t  frac = (int32_t)(((uint32_t)t >> (16 - LA_TAN_STEPS_PER_OCT_BITS)) & 0xFFu);
    if (idx >= LA_TAN_ENTRIES - 1) { idx = LA_TAN_ENTRIES - 2; frac = 255; }
    int32_t g0 = la_tan_q27[idx], g1 = la_tan_q27[idx + 1];
    int32_t g  = g0 + (int32_t)(((int64_t)(g1 - g0) * frac) >> 8);          /* Q27 */
    int32_t k  = la_res_k_q28[res > 30 ? 30 : res];                          /* Q28 */

    /* D = 1 + g*(g + k) in Q24; a1 = 1/D in Q28. One division per tick: slow path. */
    int64_t gk = ((int64_t)g * (int64_t)(g + (k >> 1))) >> 30;
    int64_t D  = ((int64_t)1 << 24) + gk;
    c->a1 = (int32_t)(((int64_t)1 << 52) / D);
    c->a2 = (int32_t)(((int64_t)g * c->a1) >> 27);
    c->a3 = (int32_t)(((int64_t)g * c->a2) >> 27);
}

static inline int32_t la_svf_lp(la_svf_t *s, const la_svf_coefs_t *c, int32_t x)
{
    /* Rounded shifts keep the low-cutoff limit cycle below ~-80 dBFS. */
    const int64_t half = (int64_t)1 << 27;
    int32_t v3 = x - s->ic2;
    int32_t v1 = (int32_t)(((int64_t)c->a1 * s->ic1 + (int64_t)c->a2 * v3 + half) >> 28);
    int32_t v2 = s->ic2 + (int32_t)(((int64_t)c->a2 * s->ic1 + (int64_t)c->a3 * v3 + half) >> 28);
    s->ic1 = la_clamp_i32(2 * v1 - s->ic1, -(1 << 29), (1 << 29));
    s->ic2 = la_clamp_i32(2 * v2 - s->ic2, -(1 << 29), (1 << 29));
    return v2;
}

static inline void la_svf_reset(la_svf_t *s) { s->ic1 = 0; s->ic2 = 0; }

#endif
