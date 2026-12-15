/* GM/GS: SC-55-style system effects (reverb + chorus), implemented from the
 * clean-room SC-55 reference (doc 4.0): the PCM chip's fixed per-sample
 * program on 20-bit words, 16K words of block-floating-point delay RAM, the
 * chorus tap LFO, and the firmware's register values per macro and GS
 * parameter. Float-free. Not used in MT-32 mode. */
#ifndef LA_SC_FX_H
#define LA_SC_FX_H

#include <stdint.h>
#include "la_config.h"

#define LA_SC_FX_RAM 16384

typedef struct {
    uint16_t *ram;                     /* LA_SC_FX_RAM words, GM mode only (la_synth.c's shared memory); NULL otherwise */
    uint16_t tv;                       /* address counter, decrements per sample */
    int32_t  x[6], y[6];               /* program working state (20-bit) */
    int32_t  rev_in, cho_in;           /* send sums used by the next sample */
    uint16_t B[12], C[12], K[10], Q[11];
    int32_t  a;                        /* chorus tap address */
    uint16_t p;                        /* chorus LFO phase (bit 15 = direction) */
    uint16_t loop, end;
    uint16_t cho_idle;                 /* samples since the chorus delay last took a nonzero word (up to LA_SC_FX_RAM:
                                        * then the whole line is zero and the chorus is skipped while its input stays 0) */
    /* current GS parameters */
    uint8_t  rev_macro, rev_char, rev_pre_lpf, rev_level, rev_time, rev_delay_fb;
    uint8_t  cho_macro, cho_pre_lpf, cho_level, cho_feedback, cho_delay, cho_rate, cho_depth, cho_send_rev;
} la_sc_fx_t;

void la_sc_fx_init(la_sc_fx_t *fx);
void la_sc_fx_reset(la_sc_fx_t *fx);                   /* GS reset: tails kept unless the macros change */                    /* Hall 2 + Chorus 3 */
/* the delay RAM from now on (cleared), or NULL: parameters still kept, la_sc_fx_sample not to be called */
void la_sc_fx_attach(la_sc_fx_t *fx, uint16_t *ram);
void la_sc_fx_reverb_macro(la_sc_fx_t *fx, uint8_t m);
void la_sc_fx_chorus_macro(la_sc_fx_t *fx, uint8_t m);
/* GS parameter 40 01 xx (0x30..0x3F); value 0..127 */
void la_sc_fx_param(la_sc_fx_t *fx, uint8_t addr, uint8_t value);

/* One sample. rev_send/cho_send: this sample's voice send sums (already
 * scaled with P(voice, send) and halved, as ADDH accumulates them); dry: the
 * stereo dry mix in 20-bit units, returned with the effect returns added. */
void la_sc_fx_sample(la_sc_fx_t *fx, int32_t rev_send, int32_t cho_send, int32_t *dry_l, int32_t *dry_r);
void la_sc_fx_block(la_sc_fx_t *fx, const int32_t *rev_send, const int32_t *cho_send, int32_t *dry_lr, uint32_t n);

/* 20-bit primitives (exposed for the voices' send accumulation) */
static inline int32_t la_sc_sext20(int32_t v) { return (int32_t)((uint32_t)v << 12) >> 12; }
/* The chip's adder saturates at 20 bits and its multiplier keeps a 26-bit product; out-of-range
 * operands (full-scale sends: a product past 26 bits, an ADDH half-product past 20) wrapped here,
 * flipping a return's sign. Both clamp the true result instead: identical within range. */
/* In 32 bits (the device has no 64-bit adder): every operand is a 20-bit word, a delay-RAM read
 * (at most 2^19), a 26-bit product shifted down, or an 8-bit coefficient (|c| <= 128), so sums
 * and products stay under 2^28. */
LA_INLINE int32_t la_sc_sat(int32_t a, int32_t b, int32_t c)
{
    int32_t s = a + b + c;
#ifdef __PI32V2__
    return __builtin_pi32v2_qasl(s, 12) >> 12;
#else
    return s > 0x7FFFF ? 0x7FFFF : s < -0x80000 ? -0x80000 : s;
#endif
}
LA_INLINE int32_t la_sc_mul(int32_t x, int32_t c)
{
    int32_t m = x * c;
#ifdef __PI32V2__
    return __builtin_pi32v2_qasl(m, 6) >> 6;
#else
    return m > 0x1FFFFFF ? 0x1FFFFFF : m < -0x2000000 ? -0x2000000 : m;
#endif
}
LA_INLINE int32_t la_sc_p(int32_t x, int32_t c)
{
#ifdef __PI32V2__
    return __builtin_pi32v2_qasl(x * c, 6) >> 11;
#else
    return la_sc_mul(x, c) >> 5;
#endif
}
LA_INLINE int32_t la_sc_addh(int32_t a, int32_t m) { return la_sc_sat(a, m >> 1, m & 1); }

#endif
