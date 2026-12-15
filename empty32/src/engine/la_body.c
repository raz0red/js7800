/* GM hybrid instrument body: see la_body.h. Constants (Q15) from
 * T60 and corner frequencies at 32 kHz: comb g = 10^(-3 D / (T60 fs)),
 * damping k = 1 - e^(-2 pi fc / fs), mode f = 2 sin(pi f / fs). */
#include <string.h>
#include "la_body.h"
#include "la_config.h"

#ifndef LA_PIANO_BODY_MODES
#define LA_PIANO_BODY_MODES 1
#endif

typedef struct {
    uint16_t ap[4];              /* all-pass delays (samples) */
    uint16_t comb[2];            /* comb delays, left / right */
    int16_t  comb_g[2];          /* feedback, Q15 */
    int16_t  damp_k;             /* feedback low-pass, Q15 */
    uint8_t  modes;
    int16_t  mode_f[2], mode_q[2], mode_gain[2];   /* SVF f (Q15), damping (Q14), gain into the body (Q12) */
    int16_t  early_q12;          /* diffuser output heard directly */
} body_cfg_t;

static const body_cfg_t cfg[LA_BODY_TYPES] = {
    /* piano: soundboard + case, T60 180 ms, damped above 3 kHz; the board's low modes ~110 / 280 Hz
     * (Q 1.5, +-1.5 dB at most; round 9, the commuted piano's body resonances) */
#if LA_PIANO_BODY_MODES
    { { 113, 173, 241, 317 }, { 601, 683 }, { 15938, 14445 }, 14587, 2, { 707, 1801 }, { 10923, 10923 }, { 1536, 1024 }, 2048 },
#else
    { { 113, 173, 241, 317 }, { 601, 683 }, { 15938, 14445 }, 14587, 0, { 0, 0 }, { 0, 0 }, { 0, 0 }, 2048 },
#endif
    /* acoustic guitar: air mode ~105 Hz, top ~210 Hz, T60 120 ms */
    { { 67, 97, 139, 193 }, { 331, 373 }, { 18066, 16751 }, 12711, 2, { 676, 1351 }, { 4096, 5461 }, { 8192, 6144 }, 2048 },
    /* hollow-body electric: one mode ~180 Hz, T60 80 ms, darker */
    { { 53, 79, 109, 151 }, { 263, 293 }, { 16116, 14862 }, 10642, 1, { 1158, 0 }, { 5461, 0 }, { 6144, 0 }, 1536 },
};

#define AP_G 19661                /* 0.6 */

void la_body_reset(la_body_t *b)
{
    memset(b, 0, sizeof *b);
}

void la_body_process(la_body_t *b, int type, const int32_t *in, int32_t *out, uint32_t n)
{
    if (type < 1 || type > LA_BODY_TYPES) return;
    const body_cfg_t *c = &cfg[type - 1];
    int any = 0;
    for (uint32_t i = 0; i < n; i++) if (in[i]) { any = 1; break; }
    if (any) b->live = 32000;                                    /* run a second of tail after the last input */
    else if (b->live <= 0) return;
    else b->live -= (int32_t)n;
    int32_t ap_g = AP_G;
    int32_t damp_k = c->damp_k, early_q12 = c->early_q12;
    int32_t comb_g0 = c->comb_g[0], comb_g1 = c->comb_g[1];
#ifdef __PI32V2__
    /* Hide compile-time non-negativity so clang emits single-insn signed mul64. */
    __asm__("" : "+r"(ap_g), "+r"(damp_k), "+r"(early_q12), "+r"(comb_g0), "+r"(comb_g1));
#endif
    int32_t buf[LA_BLOCK];
    for (uint32_t off = 0; off < n; off += LA_BLOCK) {
        uint32_t blk = n - off < LA_BLOCK ? n - off : LA_BLOCK;
        const int32_t *pin = in + off;
        int32_t *pout = out + 2 * off;
        /* body modes: resonant band-passes added to the drive (state-variable, unity peak x gain) */
        memcpy(buf, pin, blk * sizeof(int32_t));
        for (int m = 0; m < c->modes; m++) {
            int32_t mf = c->mode_f[m], mq = c->mode_q[m], mg = c->mode_gain[m];
            int32_t mlo = b->mode_lo[m], mbp = b->mode_bp[m];
#ifdef __PI32V2__
            __asm__("" : "+r"(mf), "+r"(mq), "+r"(mg));
#endif
            for (uint32_t i = 0; i < blk; i++) {
                int32_t hp = pin[i] - mlo - (int32_t)(((int64_t)mq * mbp) >> 14);
                mbp += (int32_t)(((int64_t)mf * hp) >> 15);
                mlo += (int32_t)(((int64_t)mf * mbp) >> 15);
                buf[i] += (int32_t)(((((int64_t)mbp * mq) >> 14) * mg) >> 12);
            }
            b->mode_lo[m] = mlo; b->mode_bp[m] = mbp;
        }
        /* diffusion: four Schroeder all-passes */
        for (int k = 0; k < 4; k++) {
            uint16_t L = c->ap[k], j = b->ap_i[k];
            int32_t *ap = b->ap[k];
            for (uint32_t i = 0; i < blk; i++) {
                int32_t z = ap[j];
                int32_t v = buf[i] - (int32_t)(((int64_t)z * ap_g) >> 15);
                buf[i] = z + (int32_t)(((int64_t)v * ap_g) >> 15);
                ap[j] = v;
                if (++j >= L) j = 0;
            }
            b->ap_i[k] = j;
        }
        /* decay: two damped combs (decorrelated left / right) */
        uint16_t L0 = c->comb[0], j0 = b->comb_i[0];
        uint16_t L1 = c->comb[1], j1 = b->comb_i[1];
        int32_t d0 = b->damp[0], d1 = b->damp[1];
        int32_t z0 = b->damp_out[0], z1 = b->damp_out[1];
        for (uint32_t i = 0; i < blk; i++) {
            int32_t d = buf[i];
            int32_t early = (int32_t)(((int64_t)d * early_q12) >> 12);
            z0 = b->comb[0][j0];
            d0 += (int32_t)(((int64_t)(z0 - d0) * damp_k) >> 15);
            b->comb[0][j0] = d + (int32_t)(((int64_t)d0 * comb_g0) >> 15);
            if (++j0 >= L0) j0 = 0;
            z1 = b->comb[1][j1];
            d1 += (int32_t)(((int64_t)(z1 - d1) * damp_k) >> 15);
            b->comb[1][j1] = d + (int32_t)(((int64_t)d1 * comb_g1) >> 15);
            if (++j1 >= L1) j1 = 0;
            int32_t w = early + (z0 + z1) / 4;      /* mono, as the SC-55's sampled bodies */
            pout[2 * i] += w;
            pout[2 * i + 1] += w;
        }
        b->comb_i[0] = j0; b->comb_i[1] = j1;
        b->damp[0] = d0; b->damp[1] = d1;
        b->damp_out[0] = z0; b->damp_out[1] = z1;
    }
}
