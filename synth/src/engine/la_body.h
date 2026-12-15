/* GM hybrid: instrument body (ADR-0008 round 8). A piano's soundboard and
 * case, a guitar's hollow body: the SC-55's recorded samples carry them (a
 * diffuse "echo" on the strike), a synthesised string does not. One shared
 * processor per body type, fed (mono) by every voice whose timbre asks for
 * it: four all-pass diffusers, two damped combs (left, right), and for the
 * guitars resonant body modes on the way in. Mono output (the SC-55's sampled bodies are mono), added dry. */
#ifndef LA_BODY_H
#define LA_BODY_H

#include <stdint.h>

#define LA_BODY_TYPES 3          /* 1 piano, 2 acoustic guitar, 3 hollow electric */
#define LA_BODY_AP_MAX 320
#define LA_BODY_COMB_MAX 690

typedef struct {
    int32_t  ap[4][LA_BODY_AP_MAX];
    int32_t  comb[2][LA_BODY_COMB_MAX];
    uint16_t ap_i[4], comb_i[2];
    int32_t  damp[2];            /* comb feedback low-pass states */
    int32_t  damp_out[2];        /* this sample's comb outputs */
    int32_t  mode_lo[2], mode_bp[2];
    int32_t  live;               /* samples of tail left to run (0: idle) */
} la_body_t;

void la_body_reset(la_body_t *b);
/* type 1..LA_BODY_TYPES; in: mono send (bus units), out: stereo interleaved, added */
void la_body_process(la_body_t *b, int type, const int32_t *in, int32_t *out, uint32_t n);

#endif
