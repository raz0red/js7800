#include <string.h>
#include "la_reverb.h"

/* "x m": multiply by m/256 and floor (arithmetic shift) */
static inline int32_t mul8(int32_t v, int32_t m) { return (v * m) >> 8; }
static inline int16_t s16(int32_t v) { return (int16_t)v; }                 /* 16-bit register */
static inline int32_t sat16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

typedef struct {
    uint16_t d_e;
    uint8_t  f_e;
    uint16_t ap[3], comb[3], tap_l[3], tap_r[3];
} mode_t_;

static const mode_t_ modes[3] = {
    { 576, 0xB0, { 994, 729, 78 },   { 2040, 2752, 3629 }, { 2040, 687, 1814 },  { 1019, 2072, 1 } },    /* room  */
    { 962, 0x90, { 1324, 809, 176 }, { 2619, 3545, 4519 }, { 2618, 1760, 4518 }, { 1300, 3532, 2274 } }, /* hall  */
    { 117, 0x00, { 969, 644, 157 },  { 2259, 2839, 3539 }, { 2259, 718, 1769 },  { 1136, 2128, 1 } },    /* plate */
};
static const uint8_t fb_comb1[8]  = { 0x28, 0x48, 0x60, 0x70, 0x78, 0x80, 0x90, 0x98 };
static const uint8_t fb_comb23[8] = { 0x28, 0x48, 0x60, 0x78, 0x80, 0x88, 0x90, 0x98 };
static const uint8_t wet_rhp[8]   = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x70, 0xA0, 0xE0 };
static const uint8_t wet_tap[8]   = { 0x08, 0x18, 0x28, 0x40, 0x60, 0x80, 0xA8, 0xF8 };
static const uint8_t dry_tap[8]   = { 0x10, 0x10, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20 };
static const uint8_t dry_tap_alt[8] = { 0x10, 0x20, 0x20, 0x10, 0x20, 0x10, 0x20, 0x10 };
static const uint16_t tap_tl[8]   = { 400, 624, 960, 1488, 2256, 3472, 5280, 8000 };

void la_reverb_init(la_reverb_t *r)
{
    la_reverb_lines_t *d = r->d;
    memset(r, 0, sizeof *r);
    la_reverb_attach(r, d);
    la_reverb_set(r, 0, 5, 3);                     /* power-on: Room, time 5, level 3 */
}

void la_reverb_attach(la_reverb_t *r, la_reverb_lines_t *d)
{
    r->d = d;
    if (d) memset(d, 0, sizeof *d);
}

void la_reverb_set(la_reverb_t *r, uint8_t mode, uint8_t time, uint8_t level)
{
    mode &= 3; time &= 7; level &= 7;
    if (mode != r->mode && r->d)                    /* a new structure starts from silence */
        memset(r->d, 0, sizeof *r->d);
    r->mode = mode; r->time = time; r->level = level;
    r->off = time == 0 && level == 0;
    if (mode == 3) {
        r->t_l = tap_tl[time];
        r->t_r = (uint16_t)(2 * tap_tl[time]);
        r->tap_fb = (level >= 3 && time >= 6) ? 0x60 : 0x68;
        r->wet = wet_tap[level];
        r->dry_amp = (time == 0 || (time == 1 && level == 1)) ? dry_tap_alt[level] : dry_tap[level];
        return;
    }
    const mode_t_ *m = &modes[mode];
    r->d_e = m->d_e;
    r->f_e = m->f_e;
    for (int i = 0; i < 3; i++) {
        r->ap_len[i] = m->ap[i];
        r->comb_len[i] = m->comb[i];
        r->tap_l[i] = m->tap_l[i];
        r->tap_r[i] = m->tap_r[i];
    }
    r->fb[0] = fb_comb1[time];
    r->fb[1] = r->fb[2] = fb_comb23[time];
    r->wet = wet_rhp[level];
}

void la_reverb_process(la_reverb_t *r, const int32_t *in, int32_t *out)
{
    la_reverb_lines_t *lines = r->d;
    if (r->off || !lines) {
        memset(out, 0, sizeof(int32_t) * 2 * LA_BLOCK);
        r->pos += LA_BLOCK;
        return;
    }
    if (r->mode == 3) {
        const uint32_t tm = (1u << LA_REV_TAP_BITS) - 1;
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            uint32_t n = r->pos + i;
            int32_t L = (int16_t)in[2 * i], R = (int16_t)in[2 * i + 1];
            int32_t x = s16(mul8((L >> 1) + (R >> 1), r->dry_amp));
            int32_t prev = lines->tap[(n - 1) & tm];
            int32_t fbk = lines->tap[(n - (r->t_r + 1u)) & tm];
            lines->tap[n & tm] = s16(mul8(prev, 0x68) - (x + mul8(fbk, r->tap_fb)));
            out[2 * i]     = mul8(lines->tap[(n - (r->t_l + 2u)) & tm], r->wet);
            out[2 * i + 1] = mul8(lines->tap[(n - (r->t_r + 2u)) & tm], r->wet);
        }
        r->pos += LA_BLOCK;
        return;
    }
    const uint32_t em = (1u << LA_REV_ENT_BITS) - 1, am = (1u << LA_REV_AP_BITS) - 1, cm = (1u << LA_REV_COMB_BITS) - 1;
    for (uint32_t i = 0; i < LA_BLOCK; i++) {
        uint32_t n = r->pos + i;
        int32_t L = (int16_t)in[2 * i], R = (int16_t)in[2 * i + 1];
        int32_t x = s16(mul8((L >> 2) + (R >> 2), 0x80));
        /* entrance: e[n] = (e[n-1] x F_e + x) x 0x80, output e[n - D_e] */
        lines->ent[n & em] = s16(mul8(mul8(lines->ent[(n - 1) & em], r->f_e) + x, 0x80));
        int32_t a = lines->ent[(n - r->d_e) & em];
        /* three series all-passes, g = 1/2 */
        for (int k = 0; k < 3; k++) {
            int32_t d = lines->ap[k][(n - r->ap_len[k]) & am];
            int16_t v = s16(a - (d >> 1));
            lines->ap[k][n & am] = v;
            a = s16(d + (v >> 1));
        }
        /* three parallel combs: c[n] = c[n-1] x 0x60 - (a + c[n - D] x FB) */
        for (int k = 0; k < 3; k++) {
            int32_t prev = lines->comb[k][(n - 1) & cm];
            int32_t dl = lines->comb[k][(n - r->comb_len[k]) & cm];
            lines->comb[k][n & cm] = s16(mul8(prev, 0x60) - (a + mul8(dl, r->fb[k])));
        }
        /* output taps: o = sat16(1.5 t1 + 1.5 t2 + t3), wet = o x WET */
        int32_t t1 = lines->comb[0][(n - r->tap_l[0]) & cm], t2 = lines->comb[1][(n - r->tap_l[1]) & cm], t3 = lines->comb[2][(n - r->tap_l[2]) & cm];
        out[2 * i] = mul8(sat16(t1 + (t1 >> 1) + t2 + (t2 >> 1) + t3), r->wet);
        t1 = lines->comb[0][(n - r->tap_r[0]) & cm]; t2 = lines->comb[1][(n - r->tap_r[1]) & cm]; t3 = lines->comb[2][(n - r->tap_r[2]) & cm];
        out[2 * i + 1] = mul8(sat16(t1 + (t1 >> 1) + t2 + (t2 >> 1) + t3), r->wet);
    }
    r->pos += LA_BLOCK;
}
