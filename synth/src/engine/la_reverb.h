/* MT-32 (1st gen) reverb, implemented from the clean-room specification
 * (spec 2.13): 16-bit integer arithmetic throughout.
 *
 * Room/Hall/Plate: entrance delay with a one-pole low-pass, three series
 * all-passes (g = 1/2), three parallel combs with a one-pole low-pass in the
 * loop and inverting input, one output tap per comb and channel.
 * Tap delay: one 500 ms line with a low-pass in an inverting feedback loop.
 *
 * Input: the stereo reverb send bus (LA32 bus values, before the DAC shift).
 * Output: stereo wet signal in the same units.
 */
#ifndef LA_REVERB_H
#define LA_REVERB_H

#include "la_fixed.h"

#define LA_REV_COMB_BITS  13          /* 8192 samples (longest comb 4519) */
#define LA_REV_AP_BITS    11          /* 2048 samples (longest all-pass 1324) */
#define LA_REV_ENT_BITS   10          /* 1024 samples (longest entrance 962) */
#define LA_REV_TAP_BITS   14          /* 16384 samples (tap line 16003) */

/* the delay lines (96 KB): MT-32 mode only, so they share memory with the GM-only buffers
 * (la_synth.c); NULL while that memory is GM's */
typedef struct {
    int16_t  ent[1u << LA_REV_ENT_BITS];
    int16_t  ap[3][1u << LA_REV_AP_BITS];
    int16_t  comb[3][1u << LA_REV_COMB_BITS];
    int16_t  tap[1u << LA_REV_TAP_BITS];
} la_reverb_lines_t;

typedef struct {
    la_reverb_lines_t *d;
    uint32_t pos;
    /* current parameters */
    uint8_t  mode, time, level;
    uint8_t  off;                     /* TIME 0 and LEVEL 0: fully off */
    uint16_t d_e, ap_len[3], comb_len[3], tap_l[3], tap_r[3];
    uint8_t  f_e, fb[3], wet;
    uint16_t t_l, t_r;                /* tap delay */
    uint8_t  tap_fb, dry_amp;
} la_reverb_t;

void la_reverb_init(la_reverb_t *r);
/* the delay lines from now on (cleared), or NULL: not processed, the parameters still kept */
void la_reverb_attach(la_reverb_t *r, la_reverb_lines_t *d);
void la_reverb_set(la_reverb_t *r, uint8_t mode, uint8_t time, uint8_t level);
/* in: LA_BLOCK interleaved stereo send samples (16-bit bus units);
 * out: LA_BLOCK interleaved stereo wet samples (16-bit units, before the DAC) */
void la_reverb_process(la_reverb_t *r, const int32_t *in, int32_t *out);

#endif
