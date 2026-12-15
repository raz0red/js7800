/* GM hybrid: dynamic darkening (listening round 9: "the sound gets more
 * muted as it evolves"; Marimba's hissing tail, the Tuba's sustain "less
 * electronic"). A one-pole low-pass of the partial's output, cross-faded in
 * from dry as the note ages: y = x + m(t) (lp - x), m = 1 - 2^(-t / T).
 * Two words of state per partial, the coefficients fixed for the note.
 * Timbre common bytes 10 / 11 (structures, bits 0-3) carry it in bits 4-7:
 * byte 10 the time constant T = 30 ms x 2^((n - 1) / 2) (n = 1..15:
 * 30 ms .. 3.8 s; 0 off), byte 11 the corner, a multiple of the note's
 * frequency 2^(n / 2) (1x .. 181x, at most 12 kHz). */
#ifndef LA_DARKEN_H
#define LA_DARKEN_H

#include <stdint.h>
#include "la_config.h"
#include "la_fixed.h"

typedef struct {
    int32_t  k;                  /* one-pole coefficient, Q15 (0: off) */
    int32_t  lp;                 /* its state */
    uint32_t rem_q30, r_q30;     /* dry share 2^(-t / T), Q30, and its factor per block */
} la_darken_t;

/* tcode, ccode: the 4-bit codes above; note: MIDI key */
static inline void la_darken_setup(la_darken_t *d, uint32_t tcode, uint32_t ccode, int32_t note)
{
    d->k = 0;
    d->lp = 0;
    if (!tcode) return;
    /* log2 fc, Q24: log2(440) + (note - 69) / 12 + ccode / 2, at most log2(12000) */
    la_log_t l2f = (la_log_t)147326769 + (la_log_t)(((int64_t)(note - 69) << 24) / 12) + (la_log_t)((int64_t)ccode << 23);
    if (l2f > (la_log_t)227343806) l2f = (la_log_t)227343806;
    /* k = 1 - e^(-2 pi fc / fs) = 1 - 2^(-w log2 e) */
    uint32_t w_q24 = la_exp2_u32(l2f + (la_log_t)(-197728245) + (24 << 24));
    d->k = 32768 - (int32_t)(la_gain_q30(-(la_log_t)w_q24) >> 15);
    if (d->k < 1) d->k = 1;
    /* per block: 2^(-LA_BLOCK / (fs T)), fs T = 960 x 2^((tcode - 1) / 2) samples */
    la_log_t lt = (la_log_t)(((int64_t)(tcode - 1) << 24) / 2);              /* log2(T / 30 ms) */
    uint32_t inv = la_exp2_u32(-lt + (16 << 24));                            /* 2^(-(tcode-1)/2), Q16 */
    la_log_t lr = -(la_log_t)(((int64_t)LA_BLOCK * inv << 8) / 960);        /* Q24 */
    d->r_q30 = la_gain_q30(lr);
    d->rem_q30 = 1u << 30;
}

static inline void la_darken_block(la_darken_t *d, int32_t *x)
{
    if (!d->k) return;
    int32_t m = 32768 - (int32_t)(d->rem_q30 >> 15);                        /* wet share, Q15 */
    for (uint32_t i = 0; i < LA_BLOCK; i++) {
        d->lp += (int32_t)(((int64_t)(x[i] - d->lp) * d->k) >> 15);
        x[i] += (int32_t)(((int64_t)(d->lp - x[i]) * m) >> 15);
    }
    d->rem_q30 = la_umul_sr(d->rem_q30, d->r_q30, 30);
}

#endif
