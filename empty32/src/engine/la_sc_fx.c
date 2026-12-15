/* SC-55-style system effects: the per-sample program of doc 4.0.2, register
 * values of 4.0.3. See la_sc_fx.h. */
#include <string.h>
#include "la_sc_fx.h"
#include "la_config.h"
#include "sc55_data.h"

#define SAT  la_sc_sat
#define P    la_sc_p
#define ADDH la_sc_addh
#define HI(r) ((int32_t)(int8_t)((r) >> 8))
#define LO(r) ((int32_t)(int8_t)((r) & 0xFF))

LA_INLINE int32_t NEG(int32_t x) { return -x - 1; }
LA_INLINE int32_t MIX(int32_t m1, int32_t m2) { return SAT(m1 >> 1, m2 >> 1, (m1 | m2) & 1); }

/* Safe unchecked multiply-shift when |x| <= 2^19 and -63 <= c <= 64 (product stays in 26-bit signed). */
LA_INLINE int32_t PS(int32_t x, int32_t c) { return (x * c) >> 5; }

/* 16-bit linear delay RAM (top 16 of the 20-bit signed word): drops block-FP
 * pack/unpack in the inner loop (~-62 dB RMS diff vs 14+2-bit block-FP). */
LA_INLINE int32_t RD_R(const uint16_t *ram, uint16_t tv, uint16_t base)
{
    return (int32_t)(int16_t)ram[(uint16_t)(base + tv) & (LA_SC_FX_RAM - 1)] << 4;
}

LA_INLINE void WR_R(uint16_t *ram, uint16_t tv, uint16_t base, int32_t v)
{
    ram[(uint16_t)(base + tv) & (LA_SC_FX_RAM - 1)] = (uint16_t)(int16_t)(v >> 4);
}

/* (stored value, stage output); feedback when K.lo & 0x30 */
LA_INLINE int32_t stage_r(uint16_t *ram, uint16_t tv, int32_t x, uint16_t base, int32_t klo, int32_t *out)
{
    int32_t rd = RD_R(ram, tv, base);
    int32_t f = (klo & 0x30) ? (rd >> 1) : 0;
    int32_t y = SAT(x, NEG(f), 1);
    *out = ADDH(rd, PS(y, klo));
    return y;
}

static inline uint16_t set_hi(uint16_t r, int32_t v) { return (uint16_t)((r & 0xFF) | ((uint32_t)(v & 0xFF) << 8)); }
static inline uint16_t set_lo(uint16_t r, int32_t v) { return (uint16_t)((r & 0xFF00) | (uint32_t)(v & 0xFF)); }
static inline uint16_t pre_lpf(uint8_t p)
{
    int32_t hi = 8 * p > 32 ? 32 : 8 * p, lo = 63 - 8 * p < 31 ? 31 : 63 - 8 * p;
    return (uint16_t)((hi << 8) | lo);
}

static void clear_state(la_sc_fx_t *fx)
{
    if (fx->ram) memset(fx->ram, 0, LA_SC_FX_RAM * sizeof *fx->ram);
    memset(fx->x, 0, sizeof fx->x);
    memset(fx->y, 0, sizeof fx->y);
    fx->rev_in = fx->cho_in = 0;
    fx->cho_idle = fx->ram ? LA_SC_FX_RAM : 0;                    /* (the delay RAM is all zero) */
}

static void apply_reverb(la_sc_fx_t *fx)
{
    fx->cho_idle = 0;                                             /* (the taps move: the chorus runs until proven idle again) */
    const sc_rev_macro_t *m = &sc_rev_macros[fx->rev_char & 7];
    memcpy(fx->B, m->B, sizeof fx->B);
    memcpy(fx->C, m->C, sizeof m->C);
    for (int i = 0; i < 10; i++) fx->K[i] = m->K[i];
    fx->K[1] = pre_lpf(fx->rev_pre_lpf);
    fx->K[2] = set_hi(fx->K[2], fx->rev_level);
    fx->K[3] = set_hi(fx->K[3], fx->rev_level);
    if ((fx->rev_char & 7) >= 6) {
        /* delays: echo taps at 22 + 112 x time (panning: left taps at half time) */
        uint16_t full = (uint16_t)(22 + 112 * fx->rev_time);
        uint16_t half = (fx->rev_char & 7) == 7 ? (uint16_t)(22 + 112 * (fx->rev_time >> 1)) : full;
        fx->B[6] = fx->B[10] = fx->C[2] = fx->C[6] = half;
        fx->B[7] = fx->B[11] = fx->C[3] = fx->C[7] = fx->C[8] = full;
        fx->K[9] = set_hi(fx->K[9], fx->rev_delay_fb > 95 ? 95 : fx->rev_delay_fb);
    } else {
        int32_t t = (7 * fx->rev_time + 4) / 8;
        fx->K[9] = set_hi(fx->K[9], t > 95 ? 95 : t);
    }
}

/* recompute_q0: 0 = keep the current LFO step (the macro's on a macro load) */
static void apply_chorus(la_sc_fx_t *fx, int recompute_q0)
{
    fx->cho_idle = 0;
    const sc_cho_macro_t *m = &sc_cho_macros[fx->cho_macro & 7];
    uint16_t q0 = fx->Q[0], q9 = fx->Q[9], q10 = fx->Q[10];
    memcpy(fx->Q, m->Q, sizeof fx->Q);
    fx->Q[0] = q0; fx->Q[9] = q9; fx->Q[10] = q10;      /* LFO-owned */
    fx->C[9] = m->C9;
    fx->Q[1] = pre_lpf(fx->cho_pre_lpf);
    fx->Q[2] = (uint16_t)((fx->cho_level << 8) | (fx->cho_send_rev >> 1));
    fx->Q[5] = set_hi(fx->Q[5], fx->cho_level);
    fx->Q[3] = set_lo(fx->Q[3], fx->cho_feedback >> 1);
    fx->loop = (uint16_t)(14337 + 6 * fx->cho_delay);
    fx->end  = (uint16_t)(fx->loop + 10 + 10 * fx->cho_depth);
    if (fx->end > LA_SC_FX_RAM - 1) fx->end = LA_SC_FX_RAM - 1;
    if (recompute_q0)                  /* triangle at about 0.116 x rate Hz: Q0 = 0.1188 x rate x sweep */
        fx->Q[0] = (uint16_t)(((uint32_t)fx->cho_rate * (uint32_t)(fx->end - fx->loop) * 1188u + 5000u) / 10000u);
    if (fx->a < fx->loop) fx->a = fx->loop;
    if (fx->a > fx->end)  fx->a = fx->end;
}

void la_sc_fx_reverb_macro(la_sc_fx_t *fx, uint8_t mi)
{
    const sc_rev_macro_t *m = &sc_rev_macros[mi & 7];
    fx->rev_macro = mi & 7;
    fx->rev_char = m->character; fx->rev_pre_lpf = m->pre_lpf; fx->rev_level = m->level;
    fx->rev_time = m->time; fx->rev_delay_fb = m->delay_fb;
    apply_reverb(fx);
    clear_state(fx);                   /* the effect is muted while it reconfigures */
}

void la_sc_fx_chorus_macro(la_sc_fx_t *fx, uint8_t mi)
{
    const sc_cho_macro_t *m = &sc_cho_macros[mi & 7];
    fx->cho_macro = mi & 7;
    fx->cho_pre_lpf = m->pre_lpf; fx->cho_level = m->level; fx->cho_feedback = m->feedback;
    fx->cho_delay = m->delay; fx->cho_rate = m->rate; fx->cho_depth = m->depth; fx->cho_send_rev = m->send_rev;
    fx->Q[0] = m->Q[0]; fx->Q[9] = m->Q[9]; fx->Q[10] = m->Q[10];
    apply_chorus(fx, 0);
    fx->a = m->a0;
    fx->p = m->Q[8];
    fx->C[10] = (uint16_t)(fx->end - (fx->a - fx->loop));
    fx->C[11] = (uint16_t)fx->a;
    clear_state(fx);
}

void la_sc_fx_init(la_sc_fx_t *fx)
{
    uint16_t *ram = fx->ram;
    memset(fx, 0, sizeof *fx);
    la_sc_fx_attach(fx, ram);
    la_sc_fx_reverb_macro(fx, 4);
    la_sc_fx_chorus_macro(fx, 2);
}

/* GS reset / GM On while running (measured on the reference): when the default
 * macros are already loaded the tails keep decaying (parameters back to the macro
 * values); a macro change mutes and clears as a macro load does */
void la_sc_fx_reset(la_sc_fx_t *fx)
{
    if (fx->rev_macro != 4 || fx->cho_macro != 2) { la_sc_fx_init(fx); return; }
    const sc_rev_macro_t *m = &sc_rev_macros[4];
    fx->rev_char = m->character; fx->rev_pre_lpf = m->pre_lpf; fx->rev_level = m->level;
    fx->rev_time = m->time; fx->rev_delay_fb = m->delay_fb;
    apply_reverb(fx);
    const sc_cho_macro_t *c = &sc_cho_macros[2];
    fx->cho_pre_lpf = c->pre_lpf; fx->cho_level = c->level; fx->cho_feedback = c->feedback;
    fx->cho_delay = c->delay; fx->cho_rate = c->rate; fx->cho_depth = c->depth; fx->cho_send_rev = c->send_rev;
    apply_chorus(fx, 1);
}

void la_sc_fx_attach(la_sc_fx_t *fx, uint16_t *ram)
{
    fx->ram = ram;
    if (ram) memset(ram, 0, LA_SC_FX_RAM * sizeof *ram);
}

void la_sc_fx_param(la_sc_fx_t *fx, uint8_t addr, uint8_t v)
{
    v &= 0x7F;
    switch (addr) {
    case 0x30: la_sc_fx_reverb_macro(fx, v); return;
    case 0x31: fx->rev_char = v & 7; apply_reverb(fx); clear_state(fx); return;
    case 0x32: fx->rev_pre_lpf = v & 7; break;
    case 0x33: fx->rev_level = v; break;
    case 0x34: fx->rev_time = v; break;
    case 0x35: fx->rev_delay_fb = v; break;
    case 0x38: la_sc_fx_chorus_macro(fx, v); return;
    case 0x39: fx->cho_pre_lpf = v & 7; break;
    case 0x3A: fx->cho_level = v; break;
    case 0x3B: fx->cho_feedback = v; break;
    case 0x3C: fx->cho_delay = v; break;
    case 0x3D: fx->cho_rate = v; break;
    case 0x3E: fx->cho_depth = v; break;
    case 0x3F: fx->cho_send_rev = v; break;
    default: return;
    }
    if (addr < 0x38) apply_reverb(fx);
    else apply_chorus(fx, addr == 0x3D || addr == 0x3E);
}

void la_sc_fx_block(la_sc_fx_t *fx, const int32_t *rev_sends, const int32_t *cho_sends, int32_t *dry_lr, uint32_t n)
{
    uint16_t *const ram = fx->ram;
    const uint16_t *const B = fx->B, *const C = fx->C;
    const int32_t k1h = HI(fx->K[1]), k1l = LO(fx->K[1]);
    const int32_t k2h = HI(fx->K[2]), k2l = LO(fx->K[2]);
    const int32_t k3h = HI(fx->K[3]), k3l = LO(fx->K[3]);
    const int32_t k4h = HI(fx->K[4]), k4l = LO(fx->K[4]);
    const int32_t k5l = LO(fx->K[5]);
    const int32_t k6h = HI(fx->K[6]), k6l = LO(fx->K[6]);
    const int32_t k7h = HI(fx->K[7]), k7l = LO(fx->K[7]);
    const int32_t k8h = HI(fx->K[8]), k8l = LO(fx->K[8]);
    const int32_t k9h = HI(fx->K[9]);
    const int32_t q0 = fx->Q[0];
    const int32_t q1h = HI(fx->Q[1]), q1l = LO(fx->Q[1]);
    const int32_t q2h = HI(fx->Q[2]), q2l = LO(fx->Q[2]);
    const int32_t q3h = HI(fx->Q[3]), q3l = LO(fx->Q[3]);
    const int32_t q4h = HI(fx->Q[4]), q4l = LO(fx->Q[4]);
    const int32_t q5h = HI(fx->Q[5]), q5l = LO(fx->Q[5]);

    int32_t x0 = fx->x[0], x1 = fx->x[1], x2 = fx->x[2], x3 = fx->x[3], x4 = fx->x[4], x5 = fx->x[5];
    int32_t y0 = fx->y[0], y1 = fx->y[1], y2 = fx->y[2], y3 = fx->y[3], y4 = fx->y[4], y5 = fx->y[5];
    int32_t rev_in = fx->rev_in, cho_in = fx->cho_in;
    uint16_t tv = fx->tv;
    uint16_t cho_idle = fx->cho_idle;
    int32_t a = fx->a;
    uint32_t p = fx->p;
    uint16_t c10 = fx->C[10], c11 = fx->C[11];
    uint16_t q9 = fx->Q[9], q10 = fx->Q[10];
    const uint16_t loop = fx->loop, end = fx->end;

    for (uint32_t i = 0; i < n; i++) {
        int32_t rev_send = rev_sends[i], cho_send = cho_sends[i];
        int cho_on = !(cho_idle >= LA_SC_FX_RAM && cho_in == 0);

        /* input one-pole low-passes (pre-LPF) */
        if (cho_on) y1 = MIX(PS(y1, q1h), PS(cho_in, q1l));
        y0 = MIX(PS(y0, k1h), PS(rev_in, k1l));
        /* reverb: input gain, three diffusion stages sharing K4, a fourth with K5 */
        y4 = stage_r(ram, tv, (y0 * k4h) >> 6, B[1], k4l, &y5);
        y5 = stage_r(ram, tv, y5, B[2], k4l, &x0);
        x0 = stage_r(ram, tv, x0, B[3], k4l, &x1);   x2 = RD_R(ram, tv, B[5]);
        x1 = stage_r(ram, tv, x1, B[4], k5l, &x3);   x4 = RD_R(ram, tv, C[1]);
        /* damping low-passes on the two tank halves */
        y2 = MIX(PS(y2, k7h), PS(RD_R(ram, tv, C[0]), k7l));  WR_R(ram, tv, B[0], y4);
        y3 = MIX(PS(y3, k8h), PS(RD_R(ram, tv, C[8]), k8l));  WR_R(ram, tv, B[1], y5);  WR_R(ram, tv, B[2], x0);
        /* feedback (K9.hi = time) into both halves */
        int32_t t = x3;  x3 = ADDH(t, P(y2, k9h));  x5 = ADDH(t, P(y3, k9h));  WR_R(ram, tv, B[3], x1);
        /* tank all-passes */
        x3 = ADDH(x3, PS(x2, k6h));  x2 = ADDH(x2, PS(x3, k6l));  x1 = RD_R(ram, tv, B[9]);
        x5 = ADDH(x5, PS(x4, k6h));  x4 = ADDH(x4, PS(x5, k6l));  y4 = RD_R(ram, tv, C[5]);
        t = x1;  x1 = ADDH(RD_R(ram, tv, B[8]), PS(t, k6h));  y5 = ADDH(t, PS(x1, k6l));  WR_R(ram, tv, B[4], x3);
        t = y4;  y4 = ADDH(RD_R(ram, tv, C[4]), PS(t, k6h));  x0 = ADDH(t, PS(y4, k6l));  WR_R(ram, tv, B[5], x2);  WR_R(ram, tv, C[0], x5);
        /* output taps */
        int32_t L = SAT(SAT(RD_R(ram, tv, C[6]), RD_R(ram, tv, C[2]), 0), SAT(RD_R(ram, tv, B[6]), RD_R(ram, tv, B[10]), 0), 0);
        int32_t R = SAT(SAT(RD_R(ram, tv, C[7]), SAT(RD_R(ram, tv, B[7]), RD_R(ram, tv, B[11]), 0), 0), RD_R(ram, tv, C[3]), 0);
        WR_R(ram, tv, C[1], x4);  WR_R(ram, tv, B[8], x1);  WR_R(ram, tv, B[9], y5);  WR_R(ram, tv, C[4], y4);  WR_R(ram, tv, C[5], x0);
        int32_t revL = P(L, k2h), send_a = k2l ? P(L, k2l) : 0;
        int32_t revR = P(R, k3h), send_b = k3l ? P(R, k3l) : 0;

        if (!cho_on) {
            /* chorus silent: zero still goes into delay RAM where reverb taps read across it */
            WR_R(ram, tv, C[9], 0);
            dry_lr[2 * i]     = ADDH(SAT(dry_lr[2 * i], 0, 0), revL);
            dry_lr[2 * i + 1] = ADDH(SAT(dry_lr[2 * i + 1], 0, 0), revR);
            rev_in = SAT(rev_send, 0, 0);
            cho_in = ADDH(ADDH(SAT(cho_send, 0, 0), send_a), send_b);
        } else {
            /* chorus: two linearly interpolated taps */
            int32_t nA = RD_R(ram, tv, (uint16_t)(c10 + 1));
            int32_t nB = RD_R(ram, tv, (uint16_t)(c11 + 1));
            int32_t q9h = HI(q9), q10h = HI(q10);
            int32_t s = RD_R(ram, tv, c10);
            int32_t tapA = ADDH(SAT(s, NEG(PS(s, q9h) >> 1), 1), PS(nA, q9h));
            s = RD_R(ram, tv, c11);
            int32_t tapB = ADDH(SAT(s, NEG(PS(s, q10h) >> 1), 1), PS(nB, q10h));
            WR_R(ram, tv, C[9], y1);
            int32_t l = dry_lr[2 * i], r = dry_lr[2 * i + 1];
            l = ADDH(ADDH(ADDH(l, P(tapA, q2h)), P(tapB, q4h)), revL);
            r = ADDH(ADDH(ADDH(r, P(tapA, q3h)), P(tapB, q5h)), revR);
            dry_lr[2 * i] = l; dry_lr[2 * i + 1] = r;
            rev_in = ADDH(ADDH(rev_send, PS(tapA, q2l)), PS(tapB, q4l));
            cho_in = ADDH(ADDH(ADDH(ADDH(cho_send, PS(tapA, q3l)), PS(tapB, q5l)), send_a), send_b);
            cho_idle = y1 ? 0 : (uint16_t)(cho_idle < LA_SC_FX_RAM ? cho_idle + 1 : LA_SC_FX_RAM);
        }

        /* chorus LFO */
        uint32_t d = (p >> 15) & 1;
        uint32_t f = (p & 0x3FFF) + (uint32_t)q0;
        if (f >= 0x4000) {
            int32_t target = d ? loop : end;
            if (a == target) d ^= 1;
            else a += d ? -1 : 1;
        }
        p = (p & 0x4000) | (f & 0x3FFF) | (d << 15);
        c11 = (uint16_t)a;
        c10 = (uint16_t)(end - (a - loop));
        if (p & 0x8000) q9 = (uint16_t)(p & 0x7FFF);
        else            q10 = (uint16_t)(p & 0x7FFF);
        uint32_t q = (0x4000 - p) & 0xFFFF;
        if (q & 0x8000) q10 = (uint16_t)(q & 0x7FFF);
        else            q9 = (uint16_t)(q & 0x7FFF);
        tv--;
    }

    fx->x[0] = x0; fx->x[1] = x1; fx->x[2] = x2; fx->x[3] = x3; fx->x[4] = x4; fx->x[5] = x5;
    fx->y[0] = y0; fx->y[1] = y1; fx->y[2] = y2; fx->y[3] = y3; fx->y[4] = y4; fx->y[5] = y5;
    fx->rev_in = rev_in; fx->cho_in = cho_in;
    fx->tv = tv; fx->cho_idle = cho_idle;
    fx->a = a; fx->p = (uint16_t)p;
    fx->C[10] = c10; fx->C[11] = c11;
    fx->Q[9] = q9; fx->Q[10] = q10;
}

void la_sc_fx_sample(la_sc_fx_t *fx, int32_t rev_send, int32_t cho_send, int32_t *dry_l, int32_t *dry_r)
{
    int32_t lr[2] = { *dry_l, *dry_r };
    la_sc_fx_block(fx, &rev_send, &cho_send, lr, 1);
    *dry_l = lr[0];
    *dry_r = lr[1];
}
