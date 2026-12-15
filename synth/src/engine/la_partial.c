#include <string.h>
#include "la_partial.h"
#include "la_disp_table.h"
#include "la_osc.h"
#include "la_tables.h"

/* a struck string's level from its hammer pulse alone, the pick noise left out of the pre-run
 * (M8, 2026-11-29, by listening: the pre-run over up to 1 920 samples of noise made 7-9 ms of
 * work in a note's first block); 0: the noise included */
#ifndef LA_STRIKE_PULSE_ONLY
#define LA_STRIKE_PULSE_ONLY 1
#endif

/* ---- LA32 arithmetic (spec 2.8) ----------------------------------------- */

/* the exponent's 13-bit mantissa for every 12-bit fraction (the interpolation of la32_exp_mant,
 * computed once): one SRAM read instead of two reads, a multiply and a shift.
 * Kept in SRAM (8 KiB) because random per-sample lookups from SPI flash thrash the flash cache. */
static uint16_t g_mant[4096];
static uint8_t  g_mant_ok;

void la32_tables_init(void)
{
    if (g_mant_ok) return;
    for (uint32_t f = 0; f < 4096; f++) {
        uint32_t i = f >> 3;
        g_mant[f] = (uint16_t)(la32_exp_mant[i] - (int32_t)((((uint32_t)la32_exp_mant[i] - la32_exp_mant[i + 1]) * (f & 7u)) >> 3));
    }
    g_mant_ok = 1;
}

int32_t la32_log_to_lin(int32_t v)
{
    if (v < 0) v = 0;
    if (v >= 65535) return 0;
    return (int32_t)g_mant[(uint32_t)v & 4095u] >> ((uint32_t)v >> 12);
}

/* GM mode: the same conversion with LA_GM_EXTRA_BITS more resolution (no
 * LA32 truncation grit; the SC-55 plays 16-bit samples) */
int32_t la32_log_to_lin_hi(int32_t v)
{
    if (v < 0) v = 0;
    if (v >= 65535) return 0;
    return ((int32_t)g_mant[(uint32_t)v & 4095u] << LA_GM_EXTRA_BITS) >> ((uint32_t)v >> 12);
}

/* the same with headroom above unity: a log value down to -4 octaves gives up to 16 x full scale. The
 * SC-55-style voices: a zone's level correction can boost a full-scale sample past unity, which
 * la32_log_to_lin_hi clamps (cymbals clipped by up to 2.8 octaves) */
int32_t la32_log_to_lin_boost(int32_t v)
{
    if (v >= 0) return la32_log_to_lin_hi(v);
    if (v < -(4 << 12)) v = -(4 << 12);
    return ((int32_t)g_mant[(uint32_t)v & 4095u] << LA_GM_EXTRA_BITS) << (uint32_t)(-(v >> 12));
}

#define CONV(p, v) ((p)->c.hires ? la32_log_to_lin_hi(v) : la32_log_to_lin(v))

/* log-sine of a quarter-wave position (0 .. 2^30), stepped (no interpolation) */
static inline int32_t logsin_q(uint32_t pos30)
{
    uint32_t i = pos30 >> 21;
    if (i > 511u) i = 511u;
    return (int32_t)la32_logsin[i] * 4;
}

/* log |sin| and sign of a full-cycle 32-bit phase */
static inline int32_t logsin_full(uint32_t ph, int *neg)
{
    uint32_t q = ph >> 30, pos = (ph >> 21) & 511u;
    *neg = q >= 2;
    return (int32_t)la32_logsin[(q & 1u) ? 511u - pos : pos] * 4;
}

/* TVA term: 65544 - 256 A (A in Q16 units) */
static inline int32_t tva_term(int32_t a_q16) { return 65544 - (a_q16 >> 8); }

/* -log2(x) * 4096 for a Q15 linear value (> 0) */
static int32_t lin_to_att_q15(int32_t x)
{
    if (x <= 0) return 65535;
    return (int32_t)(-(la_log2_q30((uint32_t)x << 15)) >> 12);
}

/* ---- pitch (spec 2.9) ------------------------------------------------------ */

#define P_SYNTH_A4_Q12   164678029LL       /* 4096 x (16 + log2(440/32000)), Q12 */
#define P_PCM_UNITY      20480             /* rate 1.0: 2^(P/4096 - 5) */
#define P_MAX            59392
#define C4_Q24           (3 << 22)         /* 0.75 octave: C4 relative to A4 is -0.75 */
#define LOG2_440_OVER_FS_Q24  (-103757427)    /* log2(440 / 32000) */
#define LOG2_2PI_LOG2E_Q24    (53355951)      /* log2(2 pi log2(e)) */

/* base pitch (mod 65536, no clamp) plus running terms (mod 65536, then clamp) */
static uint32_t run_pitch(int64_t base_q24_abs_q12, la_log_t running)
{
    uint32_t base = (uint32_t)(base_q24_abs_q12 >> 12) & 0xFFFFu;
    uint32_t p = (base + (uint32_t)(running >> 12)) & 0xFFFFu;
    return p > P_MAX ? P_MAX : p;
}

/* ---- lifecycle ------------------------------------------------------------- */

void la_partial_start(la_partial_t *p, const la_partial_c *c)
{
    la32_tables_init();
    memset(p, 0, sizeof *p);
    p->c = *c;
    if (c->type == LA_PT_OFF) { p->alive = 0; return; }
    p->alive = 1;
    la_env_start(&p->penv, &p->c.penv);
    la_env_start(&p->fenv, &p->c.fenv);
    la_env_start(&p->aenv, &p->c.aenv);
    p->region = 1;                   /* so the first sample starts a positive half */
    if (c->type == LA_PT_PCM && c->wave)
        p->pcm_att = (int32_t)(-(c->wave->gain >> 12));                   /* octaves Q24 -> log units */
}

void la_partial_release(la_partial_t *p)
{
    if (!p->alive || p->released) return;
    p->released = 1;
    p->lfo_on = 0;
    la_env_release(&p->penv, &p->c.penv);
    la_env_release(&p->fenv, &p->c.fenv);
    la_env_release(&p->aenv, &p->c.aenv);
}

/* Stolen (spec 2.10): A falls at the fastest rate (about 1.83 units per
 * sample) to 64 and the partial is cut shortly after. */
void la_partial_abort(la_partial_t *p)
{
    if (!p->alive) return;
    p->aborting = 1;
    p->lfo_on = 0;
}

/* Symmetric triangle in [-1, 1) Q24 from a 32-bit phase. */
static inline la_log_t lfo_tri(uint32_t ph)
{
    int32_t s = (int32_t)ph;
    if (s < 0) s = -(s + 1);
    return (la_log_t)((s >> 6) - (1 << 24));
}

#define ABORT_STEP_Q16   119931             /* 1.83 units per sample */
#define ABORT_FLOOR      (64 * LA_UNIT)

static void control_tick(la_partial_t *p, const la_part_mod_t *m, int32_t *a_target)
{
    const la_partial_c *c = &p->c;

    /* ENV MODE 1: note-off is ignored; after T1..T4 go straight to release. */
    if (c->no_sustain && !p->released && !p->aborting && p->aenv.seg == c->aenv.n)
        la_partial_release(p);

    la_log_t pe = la_env_tick(&p->penv, &c->penv);
    la_log_t fe = c->type == LA_PT_STRING ? 0 : la_env_tick(&p->fenv, &c->fenv);   /* (a string has no TVF) */
    la_log_t shift = 0;
    if (!c->skip_vol)
        shift = la_tva_base_from(c->tva_static, m->vol_att, c->res) - la_tva_base_from(c->tva_static, c->vol0, c->res);
    la_log_t ae = la_env_tick_shift(&p->aenv, &c->aenv, p->released ? p->aenv.applied : shift);
    if (!la_env_active(&p->aenv)) { p->alive = 0; return; }

    /* LFO idles until the pitch envelope reaches sustain; stops in release. */
    if (!p->lfo_on && !p->released && !p->aborting && p->penv.seg == c->penv.n) { p->lfo_on = 1; p->lfo_phase = 0x40000000u; }
    la_log_t lfo = 0;
    if (p->lfo_on) {
        p->lfo_phase += c->lfo_inc;
        int32_t wheel = (int32_t)(((int64_t)m->mod * 127) >> 24);          /* 0..127 */
        la_log_t depth = c->lfo_depth + (la_log_t)(((int64_t)wheel * c->lfo_sens * 8192) / 128);
        lfo = (la_log_t)(((int64_t)lfo_tri(p->lfo_phase) * depth) >> 24);
    }
    la_log_t running = m->tune + pe + lfo;
    if (c->bender) running += m->bend;

    int32_t amp = ae;                                                        /* Q16 units */
    if (p->aborting) {
        int32_t a0 = p->amp_init ? p->amp : amp;
        amp = a0 - ABORT_STEP_Q16 * (int32_t)LA_BLOCK;
        if (amp <= ABORT_FLOOR) { amp = ABORT_FLOOR; p->aborting = 2; }
    }
    *a_target = amp;

    if (c->type != LA_PT_PCM) {                                              /* synth and string */
        /* integer pitch with the 1st-gen wrap; saw runs an octave below */
        int64_t base = (int64_t)c->pitch - (c->saw ? LA_OCTAVE_Q24 : 0) + P_SYNTH_A4_Q12;
        uint32_t P = run_pitch(base, running);
        uint32_t step20 = la_exp2_u32((la_log_t)((4u << 24) + (P << 12))) & ~1u;   /* against a 2^20 cycle */
        p->inc = step20 << 12;
        if (c->type == LA_PT_STRING) return;                                /* the rest is the synth's shape */

        uint32_t q_tgt;
        /* cutoff C (units) = base + envelope, capped */
        int32_t cu = c->c_base + fe;
        if (cu > c->c_max) cu = c->c_max;
        int32_t over = cu - 128 * LA_UNIT;                                   /* units above the oscillator */
        int32_t res_base = ((31 - (int32_t)c->res) * 1024) - 4096;          /* 6.0 - 1.5 (31 - res) dB */
        if (over <= 0) {
            /* frozen at the C = 128 shape (a sine), losing 0.75 dB (512 log units) per unit */
            q_tgt = 0x40000000u;
            p->cut_att = (-over) >> 7;
            p->res_att = res_base + 31640 + p->cut_att;                    /* + 46.5 dB below 128 */
            p->res_inc = p->inc;
        } else {
            /* each edge is a quarter sine at f_c = f_osc x 2^((C - 128) / 16) */
            la_log_t oct = (la_log_t)(((int64_t)over << 20) / LA_UNIT);       /* Q8.24 octaves */
            q_tgt = la_exp2_u32((30 << 24) - oct);
            p->cut_att = 0;
            /* resonance level: sin(pi/2 (C - 128)/16) fade up to C = 144, floor -48 dB */
            int32_t fade = 0;
            if (over < 16 * LA_UNIT) {
                int32_t s = la_sine_read((uint32_t)(((int64_t)over << 14) / LA_UNIT) << 12);
                fade = lin_to_att_q15(s);
                if (fade > 32656) fade = 32656;
            }
            p->res_att = res_base + fade;
            uint64_t ri = ((uint64_t)p->inc * la_exp2_u32((16 << 24) + oct)) >> 16;
            p->res_inc = ri > 0x7FFFFFFFu ? 0x7FFFFFFFu : (uint32_t)ri;
        }
        /* decay (4k + h) x 256 log units per ring cycle, per sample in Q8 */
        for (int h = 0; h < 2; h++)
            p->res_dec_step[h] = (uint32_t)(((uint64_t)(4u * c->res_k + (uint32_t)h) * 256u * p->res_inc) >> 24);
        if (c->noise) {
            /* band centre fc = f_note x 2^((C - 128) / 16), at most 9.6 kHz: f = 2 sin(pi fc / fs) */
            la_log_t lfc = (la_log_t)(c->pitch + running) + LOG2_440_OVER_FS_Q24
                         + (la_log_t)(((int64_t)over << 20) / LA_UNIT);                   /* log2(fc / fs) */
            if (lfc > -28455751) lfc = -28455751;                                        /* log2(0.3) */
            uint32_t ph = la_exp2_u32(lfc + (31 << 24));                                 /* fc / fs of a half cycle (2^31) */
            int32_t f = 2 * la_sine_read(ph);
            /* Chamberlin SVF stability bound: f^2 + 2 q f < 4 (keep <= 3.2 for clean margin,
             * especially at res = 0 where q = 2.0 and f > 0.79 would oscillate at Nyquist). */
            int32_t q = (c->noise == 5) ? (c->nz_damp_q14 >> 2) : c->nz_damp_q14;
            if (q < 256) q = 256;
            while ((int64_t)f * (2 * (int64_t)q + ((int64_t)f >> 1)) > 1717986918LL && f > 256)
                f -= (f >> 4) + 1;
            p->nz_f = f;
        }
        if (q_tgt < 0x00800000u) q_tgt = 0x00800000u;                       /* C <= 240 */
        uint32_t k_tgt = (uint32_t)(((uint64_t)1 << 54) / q_tgt);
        /* positive half: 50 % halving per 64 PW' units above 128, never shorter than two edges */
        uint32_t pos = 0x80000000u;
        if (c->pw > 128) pos = la_exp2_u32((31 << 24) - (((int32_t)c->pw - 128) << 18));
        if (pos < 2 * q_tgt) pos = 2 * q_tgt;
        /* the shape glides to the new cutoff over the block (no per-block steps) */
        if (!p->shape_init) { p->quarter = q_tgt; p->edge_k = k_tgt; p->pos_len = pos; p->shape_init = 1; }
        p->q_step = (int32_t)(((int64_t)q_tgt - p->quarter) / (int64_t)LA_BLOCK);
        p->k_step = (int32_t)(((int64_t)k_tgt - p->edge_k) / (int64_t)LA_BLOCK);
        p->p_step = (int32_t)(((int64_t)pos - p->pos_len) / (int64_t)LA_BLOCK);
    } else {
        int64_t base = (int64_t)c->pitch - c->wave->root_pitch + ((int64_t)P_PCM_UNITY << 12);
        uint32_t P = run_pitch(base, running);
        if (c->ref_pitch) {
            /* The 16-bit wrap and the clamp (spec 2.9) act on the reference's pitch
             * value: key terms plus the wave's own tuning offset. Our substitute
             * has a different native pitch, so its value is shifted by a constant:
             * play it linearly unless the reference would wrap or clamp, then
             * follow the reference (a note pitched far down wraps to the maximum
             * and its one-shot runs out at once: silent, as on the reference). */
            int64_t lin = (base >> 12) + (running >> 12);
            int64_t rlin = (((int64_t)c->pitch + C4_Q24 + ((int64_t)c->ref_pitch << 12)) >> 12) + (running >> 12);
            uint32_t rp = run_pitch((int64_t)c->pitch + C4_Q24 + ((int64_t)c->ref_pitch << 12), running);
            int64_t q = ((int64_t)rp == rlin) ? lin : (int64_t)rp + (lin - rlin);
            P = q < 0 ? 0u : q > 0xFFFF ? 0xFFFFu : (uint32_t)q;
        }
        /* rate = 2^(P/4096 - 5), position with 8 fractional bits */
        p->pcm_inc = la_exp2_u32((la_log_t)((P << 12) - (5 << 24) + (16 << 24))) & ~0xFFu;
        if (c->pcm_filter) {
            /* GM: fc = f_note x 2^((C - 128)/16); one-pole a = 1 - 2^(-2 pi log2(e) fc/fs) */
            int32_t cu = c->c_base + fe;
            if (cu > 240 * LA_UNIT) cu = 240 * LA_UNIT;
            la_log_t lfc = (la_log_t)(c->pitch + running) + LOG2_440_OVER_FS_Q24
                         + (la_log_t)(((int64_t)(cu - 128 * LA_UNIT) << 20) / LA_UNIT);   /* log2(fc/fs) */
            la_log_t ly = lfc + LOG2_2PI_LOG2E_Q24;                                        /* log2(y) */
            int32_t a;
            if (ly > (3 << 24)) a = 32767;
            else {
                uint32_t y_q24 = la_exp2_u32(ly + (24 << 24));                              /* y in Q24 */
                a = 32768 - (int32_t)(la_gain_q30(-(la_log_t)y_q24) >> 15);
            }
            p->flt_a = a < 1 ? 1 : a > 32767 ? 32767 : a;
        }
    }
}

/* One synth sample, signed 14-bit scale. */
static inline int32_t synth_sample(la_partial_t *p, int32_t tva)
{
    uint32_t ph = p->phase, Q = p->quarter, P = p->pos_len;
    uint8_t neg = ph >= P;
    uint32_t t = neg ? ph - P : ph;
    uint32_t L = neg ? 0u - P : P;
    if (neg != p->region) {                                    /* half-cycle start: resonance restarts */
        p->region = neg;
        p->res_phase = 0;
        p->res_dec = 0;
    }
    int32_t sq_att, win;
    if (t < Q) {
        uint32_t pos30 = (uint32_t)(((uint64_t)t * p->edge_k) >> 24);
        sq_att = logsin_q(pos30);
        win = sq_att;                                          /* resonance x leading edge */
    } else if (t >= L - Q) {
        uint32_t pos30 = (uint32_t)(((uint64_t)(t - (L - Q)) * p->edge_k) >> 24);
        if (pos30 > 0x3FFFFFFFu) pos30 = 0x3FFFFFFFu;
        sq_att = logsin_q(0x3FFFFFFFu - pos30);                 /* falling: cos */
        win = 2 * sq_att;                                      /* x trailing edge squared */
    } else {
        sq_att = 0;
        win = 0;
    }
    int saw_neg = 0, sneg = 0;
    int32_t saw_att = 0;
    if (p->c.saw) saw_att = logsin_full(ph + 0x40000000u, &saw_neg);   /* cos at the internal rate */

    int32_t main_lin = CONV(p, sq_att + tva + p->cut_att + saw_att);
    if (neg ^ saw_neg) main_lin = -main_lin;

    /* the resonance: its log-sine term is never negative, so once the rest is at the floor
     * (65535: decayed, or a low resonance level) the conversion gives 0 whatever the phase */
    int32_t res_lin = 0;
    int32_t res_base = p->res_att + (int32_t)(p->res_dec >> 8) + win + tva + saw_att;
    if (res_base < 65535) {
        int32_t rs_att = logsin_full(p->res_phase, &sneg);
        res_lin = CONV(p, res_base + rs_att);
        if (neg ^ sneg ^ saw_neg) res_lin = -res_lin;
    }
    p->res_phase += p->res_inc;
    p->res_dec += p->res_dec_step[neg];
    if (p->res_dec > (65535u << 8)) p->res_dec = 65535u << 8;

    p->phase = ph + p->inc;
    p->quarter += (uint32_t)p->q_step;
    p->edge_k  += (uint32_t)p->k_step;
    p->pos_len += (uint32_t)p->p_step;
    return main_lin + res_lin;
}

/* stored sample -> log attenuation and sign */
static inline int32_t pcm_word_att(const la_wave_t *w, const int16_t *pcm, uint32_t idx, int *neg)
{
    int32_t x = pcm[w->offset + idx];
    if (w->codec == LA_CODEC_LA32LOG) {
        uint32_t word = (uint16_t)x;
        *neg = (word >> 15) & 1u;
        return (int32_t)(32787u - (word & 0x7FFFu)) * 2;
    }
    *neg = x < 0;
    int32_t a = x < 0 ? -x : x;
    return a ? 40 + lin_to_att_q15(a > 32767 ? 32767 : a) : 65535;
}

static inline int32_t pcm_conv(const la_partial_t *p, const la_wave_t *w, const int16_t *pcm, uint32_t idx, int32_t add)
{
    int neg;
    int32_t v = CONV(p, pcm_word_att(w, pcm, idx, &neg) + add);
    return neg ? -v : v;
}

static inline int32_t pcm_sample(la_partial_t *p, const la_bank_t *bank, int32_t tva)
{
    const la_wave_t *w = p->c.wave;
    const int16_t *pcm = bank->pcm;
    uint32_t pos = p->pcm_pos;
    uint32_t idx = pos >> 16;
    if (w->loop_len) {
        uint32_t loop_end = w->loop_start + w->loop_len;
        while (idx >= loop_end) { pos -= w->loop_len << 16; idx = pos >> 16; }
    } else if (idx >= w->length) {
        p->alive = 0;
        return 0;
    }
    int32_t add = tva + p->pcm_att;
    int32_t s0 = 0, s1 = 0;
    if (w->codec == LA_CODEC_QOAX) {                            /* coded: linear int16 window in play order */
        if (p->pcm_inc >= (64u << 16)) {
            if (!w->loop_len) {
                /* Pitch-wrapped one-shot (spec 2.9): runs out immediately (silent)
                 * without decoding the entire QOAX stream just to discard it. */
                p->alive = 0;
                return 0;
            }
            const la_qx_state_t *snap = la_bank_qx_snap(bank, w);
            if (idx < w->loop_start && snap) {
                /* Pitch-wrapped looped wave: enters the loop on the next sample;
                 * jump straight to the loop-start snapshot to avoid decoding the
                 * attack at 2048x speed. */
                pos = (w->loop_start << 16) | (pos & 0xFFFFu);
                idx = w->loop_start;
                if (p->qx_on && p->qx) la_qx_rd_jump_loop(p->qx, snap);
            }
        }
        la_qx_rd_t *r = p->qx;
        if (!p->qx_on) {
            if (!(r = p->qx = la_qx_rd_alloc())) { p->alive = 0; return 0; }   /* (all readers in use) */
            const la_qx_state_t *snap = la_bank_qx_snap(bank, w);
            if (w->loop_len && idx >= w->loop_start && snap) {
                r->slot = -1;
                r->lc_readonly = 0;
                la_qx_rd_jump_loop(r, snap);
            } else {
                la_qx_rd_start(r, bank->code + w->offset, w->length, w->loop_len ? w->loop_start : w->length, snap);
            }
            p->qx_on = 1;
        }
        if (add < 65535) {
            int32_t g = CONV(p, add);
            s0 = la_mul_s16_sr14((int16_t)r->win[1], g);
            s1 = (w->loop_len || idx + 1 < w->length) ? la_mul_s16_sr14((int16_t)r->win[2], g) : 0;
        }
        if (w->loop_len || ((pos + p->pcm_inc) >> 16) < w->length)
            la_qx_rd_step(r, ((pos + p->pcm_inc) >> 16) - idx);   /* decoded even when inaudible: the stream is sequential */
    } else if (add < 65535) {                                          /* (a word's log value is >= 0: at the floor both are 0) */
        s0 = pcm_conv(p, w, pcm, idx, add);
        if (w->loop_len) {
            uint32_t nx = idx + 1 >= w->loop_start + w->loop_len ? w->loop_start : idx + 1;
            s1 = pcm_conv(p, w, pcm, nx, add);
        } else {
            s1 = idx + 1 < w->length ? pcm_conv(p, w, pcm, idx + 1, add) : 0;     /* end: silence */
        }
    }
    p->pcm_pos = pos + p->pcm_inc;
    if (p->c.no_interp) return s0;                              /* ring-mod slave PCM */
    int32_t f = (int32_t)((pos >> 9) & 127u);                   /* top 7 of 8 fraction bits */
    int32_t y = s0 + (((s1 - s0) * f) >> 7);
    if (p->c.pcm_filter) {                                      /* GM: two one-poles, 12 dB/octave */
        p->flt_s1 += (int32_t)(((int64_t)(y - p->flt_s1) * p->flt_a) >> 15);
        p->flt_s2 += (int32_t)(((int64_t)(p->flt_s1 - p->flt_s2) * p->flt_a) >> 15);
        y = p->flt_s2;
    }
    return y;
}

/* ---- struck string (GM hybrid, ADR-0008) ------------------------------------
 * A Karplus-Strong loop: a ring delay of D samples, a symmetric 3-tap low-pass
 * (exactly one sample of delay; its gain sets the fundamental's T60) and a
 * first-order all-pass for the fraction, so the loop is one period long.
 * The strike adds a half-sine hammer pulse (narrower = harder = brighter),
 * minus itself delayed by the hammer position (the comb of a string struck
 * at 1/n of its length). Values are Q15 in the delay. */

#define STR_K_Q24  167198116LL
#define LA_STR_EQ_TAIL 96u                      /* the excitation band's ring-out (3 ms) */                  /* 3 log2(10) (60 dB), Q24 */

static __attribute__((noinline)) void string_strike_level(la_partial_t *p, uint8_t worker);

static void string_block(la_partial_t *p, int32_t share_str_A, uint8_t worker)
{
    if (!p->str_buf) { p->alive = 0; return; }
    /* hold: past it no loop damping (every harmonic decays alike) and the hold's T60 */
    if (!p->str_init) p->str_age = 0;
    int held = p->c.str_hold_n && p->str_age >= p->c.str_hold_n;
    if (p->str_age < 0x7FFFFFFFu) p->str_age += LA_BLOCK;
    /* the damper: released, the felt on the string (the upper harmonics go first) */
    la_log_t t60 = held ? p->c.str_t60_hold : p->c.str_t60;
    int damped = p->released && p->c.str_t60_damper && p->c.str_t60_damper < t60;
    if (damped) t60 = p->c.str_t60_damper;
    /* the loop's set-up depends on these and the pitch only: kept while they stay */
    uint8_t mode = (uint8_t)(1 | held << 1 | damped << 2);
    if (p->str_init && mode == p->str_mode && p->inc == p->str_last_inc) return;
    p->str_mode = mode;
    p->str_last_inc = p->inc;
    /* period N (Q16 samples) from the oscillator's phase increment */
    uint32_t inc = p->inc ? p->inc : 1u;
    uint64_t n_q16 = ((uint64_t)1 << 48) / inc;
    if (!p->str_init) {
        /* strings that fit keep 32-bit samples in the same memory (half as many) */
        p->str_wide = n_q16 < ((uint64_t)(LA_STR_MAX / 2 - 8) << 16);
        p->str_len = p->str_wide ? LA_STR_MAX / 2 : LA_STR_MAX;
    }
    if (n_q16 > ((uint64_t)(p->str_len - 2) << 16)) n_q16 = (uint64_t)(p->str_len - 2) << 16;
    if (n_q16 < (4u << 16)) n_q16 = 4u << 16;
    /* stiffness: the all-pass chain's coefficient and its delay at the fundamental, which the
     * delay line gives back (table: quarter-octave steps of N from 4 samples) */
    p->str_da = 0;
    if (p->c.str_stiff) {
        int32_t c = p->c.str_stiff - 1;
        la_log_t ix = (la_log2_q30((uint32_t)n_q16) + (14 << 24) - (2 << 24)) * 4;     /* (log2 N - 2) x 4, Q24 */
        if (ix < 0) ix = 0;
        if (ix > (la_log_t)(LA_DISP_NI - 1) << 24) ix = (la_log_t)(LA_DISP_NI - 1) << 24;
        int32_t i = (int32_t)(ix >> 24), fr = (int32_t)((ix >> 8) & 0xFFFF);
        int32_t i2 = i + 1 < LA_DISP_NI ? i + 1 : i;
        p->str_da = la_disp_a[c][i] + (((la_disp_a[c][i2] - la_disp_a[c][i]) * fr) >> 16);
        int64_t dd = la_disp_d[c][i] + (((int64_t)(la_disp_d[c][i2] - la_disp_d[c][i]) * fr) >> 16);
        if ((uint64_t)dd + (6u << 16) < n_q16) n_q16 -= (uint64_t)dd;
        else p->str_da = 0;
    }
    /* N = D + 1 (filter) + d (all-pass, 0.5 <= d < 1.5) */
    uint32_t D = (uint32_t)((n_q16 - (3u << 15)) >> 16);
    int32_t d = (int32_t)(n_q16 - ((uint64_t)(D + 1) << 16));                 /* Q16 */
    p->str_D = D;
    /* all-pass with phase delay d at the fundamental: c = sin((1 - d) w/2) / sin((1 + d) w/2) */
    uint32_t hw = inc >> 1;
    int32_t sn = la_sine_read((uint32_t)la_smul_sr((int32_t)hw, 65536 - d, 16));   /* (1 - d) may be negative */
    int32_t sd = la_sine_read((uint32_t)la_smul_sr((int32_t)hw, 65536 + d, 16));
    p->str_c = sd > 0 ? (int32_t)(((int64_t)sn << 15) / sd) : 0;
    /* loop gain: T60 of the fundamental; per period 2^(-K N / (fs T60)), over the filter's gain there */
    uint32_t t60_q16 = la_exp2_u32(t60 + (16 << 24));
    if (t60_q16 < 1000) t60_q16 = 1000;
    /* (both positive; shift down when lg_den > 32 bits so pi32v2 always uses the hardware
     * 64 / 32 divide instruction rather than __udivdi3) */
    uint64_t lg_num = (uint64_t)STR_K_Q24 * n_q16, lg_den = 32000ull * t60_q16;
    while (lg_den > 0xFFFFFFFFull) { lg_num >>= 1; lg_den >>= 1; }
    la_log_t lg = -(la_log_t)(lg_num / (uint32_t)lg_den);
    int32_t cw = la_sine_read(inc + 0x40000000u);                             /* cos w0, Q15 */
    /* damping at most 0.9 of what the fundamental's decay allows (high keys) */
    int32_t s = damped ? 16384 : held ? 0 : p->c.str_damp_q15;
    int64_t loss = (int64_t)(0x40000000u - la_gain_q30(lg));                 /* 1 - per-period gain, Q30 */
    int32_t omc = 32768 - cw;
    if (omc > 0) {
        int64_t smax = ((loss * 29491) >> 15) / omc;                          /* Q15 */
        if (s > smax) s = (int32_t)smax;
    }
    int32_t h0 = (32768 - s) + (int32_t)(((int64_t)s * cw) >> 15);          /* filter gain at w0, Q15 */
    if (h0 < 64) h0 = 64;
    lg -= la_log2_q30((uint32_t)h0 << 15);
    uint32_t g = lg >= 0 ? 0x3FFFFC00u : la_gain_q30(lg);
    if (g > 0x3FFFFC00u) g = 0x3FFFFC00u;                                    /* below 1 at DC */
    p->str_b1 = (int32_t)(((int64_t)g * (32768 - s)) >> 15);
    p->str_b0 = (int32_t)(((int64_t)g * s) >> 16);
    if (!p->str_init) {
        p->str_init = 1;
        memset(p->str_buf, 0, LA_STR_MAX * sizeof(int16_t));
        uint32_t N = (uint32_t)(n_q16 >> 16);
        uint32_t W = (uint32_t)p->c.str_hammer_w;
        p->str_W = W;
        p->str_einc = 0x80000000u / W;
        p->str_P = (uint32_t)(((uint64_t)N * (uint32_t)p->c.str_pos_q15) >> 15);
        if (share_str_A > 0) {
            p->str_A = share_str_A;
            p->str_lfsr = 0xACE1u;
            p->str_nz1 = p->str_nz2 = 0;
            p->str_eqb = p->str_eql = 0;
        } else {
            p->str_A = 12000;
            string_strike_level(p, worker);
        }
    }
}

static inline int32_t string_pulse(const la_partial_t *p, uint32_t n)
{
    int32_t e = n < p->str_W ? la_mul_s17_sr15(la_sine_read(n * p->str_einc), p->str_A) : 0;
    if (n < 4)                                                                /* strike click: a 4-sample half-sine (2-6 kHz) */
        e += la_mul_s17_sr15(la_sine_read((uint32_t)(2 * n + 1) << 28), la_smul_sr(p->str_A, p->c.str_click_q15, 15));
    return e;
}

/* ring access in Q8 (16-bit rings hold the integer part) */
static inline int32_t str_get(const la_partial_t *p, uint32_t k)
{
    return p->str_wide ? ((const int32_t *)(const void *)p->str_buf)[k] : (int32_t)p->str_buf[k] * 256;
}

static inline void str_put(la_partial_t *p, uint32_t k, int32_t v)
{
    if (v > 32767 * 256) v = 32767 * 256;
    if (v < -32768 * 256) v = -32768 * 256;
    if (p->str_wide) ((int32_t *)(void *)p->str_buf)[k] = v;
    else p->str_buf[k] = (int16_t)((v + 128) >> 8);
}

/* one loop step: the string's next sample (Q8), the strike added while it lasts. cold: the strike's
 * pre-run before the ring is first read back (r, the loop filter's states and so y all 0), and
 * put: whether the sample is written to the ring */
static inline __attribute__((always_inline)) int32_t string_step_x(la_partial_t *p, int cold, int put, int with_noise)
{
    uint32_t w = p->str_w, L = p->str_len;
    int32_t y = 0;
    if (!cold) {
        int32_t r = str_get(p, w >= p->str_D ? w - p->str_D : w + L - p->str_D);   /* Q8 */
        y = la_str_loop_mac(p->str_b0, r + p->str_r2, p->str_b1, p->str_r1);
        p->str_r2 = p->str_r1;
        p->str_r1 = r;
    }
    int32_t ap = (int32_t)((((int64_t)p->str_c * (y - p->str_apy)) + (1 << 14)) >> 15) + p->str_apx;
    p->str_apx = y;
    int32_t fr = ap;                                                           /* the fractional all-pass's own output */
    if (p->str_da) {
        /* stiffness: two retuned first-order all-passes, more delay low than high */
        int32_t x = ap;
        for (int k = 0; k < LA_DISP_M; k++) {
            int32_t o = (int32_t)(((int64_t)p->str_da * (x - p->str_dy[k])) >> 15) + p->str_dx[k];
            p->str_dx[k] = x;
            p->str_dy[k] = o;
            x = o;
        }
        ap = x;
    }
    int32_t disp = ap;
    uint32_t n = p->str_n;
    int32_t ex = 0;                                                           /* the excitation this sample (Q8) */
    if (n < p->str_W + p->str_P + 1) {
        int32_t e = string_pulse(p, n);
        if (p->str_P && n >= p->str_P) e -= string_pulse(p, n - p->str_P);
        ex += e * 256;
        p->str_n = n + 1;
    }
    if (with_noise && n < p->c.str_noise_n) {
        /* pick noise: 32-bit LFSR (taps 32 22 2 1), fading out linearly */
        uint32_t l = p->str_lfsr;
        l = (l >> 1) ^ (-(l & 1u) & 0x80200003u);
        p->str_lfsr = l;
        /* the fade a0 (N - n) / N (truncated; a0 >= 0), stepped as a quotient and remainder: one
         * division a strike, none a sample (n counts up by one from 0) */
        uint32_t N = p->c.str_noise_n;
        if (n == 0) {
            uint32_t a0 = (uint32_t)(int32_t)(((int64_t)p->str_A * p->c.str_noise_q15) >> 15);
            p->str_nqa = a0 / N; p->str_nra = a0 % N;
            p->str_nq = a0; p->str_nr = 0;
            p->str_nk = (uint32_t)p->c.str_noise_k << 15;
        }
        int32_t amp = (int32_t)p->str_nq;
        {
            uint32_t fade_q = p->str_nq - p->str_nqa, fade_r = p->str_nr;
            if (fade_r < p->str_nra) { fade_r += N; fade_q--; }
            p->str_nq = fade_q; p->str_nr = fade_r - p->str_nra;
        }
        int32_t z = (int32_t)(((int64_t)(int16_t)(l >> 16) * amp) >> 7);     /* +-amp in Q8 */
        int32_t nk = p->c.str_noise_k;
        if (p->c.str_noise_kd) {                                              /* the soundboard knock: contracting */
            nk = (int32_t)(p->str_nk >> 15);
            p->str_nk = (uint32_t)(((uint64_t)p->str_nk * p->c.str_noise_kd) >> 30);
        }
        p->str_nz1 += (int32_t)(((int64_t)(z - p->str_nz1) * nk) >> 15);
        p->str_nz2 += (int32_t)(((int64_t)(p->str_nz1 - p->str_nz2) * nk) >> 15);
        ex += p->str_nz2;
        if (n >= p->str_W + p->str_P + 1) p->str_n = n + 1;
    }
    if (p->c.str_eq_f) {
        /* the body folded into the excitation (commuted synthesis): a presence band, a state-variable
         * band-pass added at gain k, run on the strike and LA_STR_EQ_TAIL samples after it */
        uint32_t end = p->str_W + p->str_P + 1;
        if (p->c.str_noise_n > end) end = p->c.str_noise_n;
        if (n < end + LA_STR_EQ_TAIL) {
            int32_t hp = ex - p->str_eql - (int32_t)(((int64_t)p->c.str_eq_q * p->str_eqb) >> 14);
            p->str_eqb += (int32_t)(((int64_t)p->c.str_eq_f * hp) >> 15);
            p->str_eql += (int32_t)(((int64_t)p->c.str_eq_f * p->str_eqb) >> 15);
            ex += (int32_t)(((((int64_t)p->str_eqb * p->c.str_eq_q) >> 14) * p->c.str_eq_k) >> 12);
            if (n >= end) p->str_n = n + 1;
        }
    }
    ap += ex;
    if (ap >= -512 && ap <= 512) ap = 0;                                      /* ends limit cycles below -78 dBFS */
    p->str_apy = p->str_da ? fr + (ap - disp) : ap;                           /* (the strike rides on its state, as before) */
    if (put) str_put(p, w, ap);
    p->str_w = w + 1 >= L ? 0 : w + 1;
    return ap;
}

/* The strike's amplitude for a 16000 peak in the string (velocity loudness is
 * the TVA's): the strike is run once silently and its peak measured, then the
 * string restarts with the pulse scaled (the loop is linear), so the output
 * has no level step where the strike ends. */
static inline void strike_peak(const la_partial_t *p, uint32_t *pk, int32_t v, int in)
{
    if (!in) return;
    if (v > 32767 * 256) v = 32767 * 256;
    if (v < -32768 * 256) v = -32768 * 256;
    if (!p->str_wide) v = ((v + 128) >> 8) * 256;
    uint32_t a = (uint32_t)(v < 0 ? -v : v);
    if (a > *pk) *pk = a;
}

/* Compact 1 KB direct-mapped cache for string_strike_level() results (2 x 64
 * entries, one per core for lock-free dual-core rendering; cleared on init/mode switch). */
#define LA_STRIKE_CACHE_N 64u
static struct { uint32_t tag; int32_t str_A; } g_strike_cache[2][LA_STRIKE_CACHE_N] __attribute__((aligned(32)));

void la_strike_cache_reset(void)
{
    memset(g_strike_cache, 0, sizeof g_strike_cache);
}

static inline void strike_hash_mix(uint32_t *h1, uint32_t *h2, uint32_t v)
{
    *h1 = (*h1 ^ v) * 2654435761u;
    *h2 = (*h2 ^ v) * 2246822519u;
}

static __attribute__((noinline)) void string_strike_level(la_partial_t *p, uint8_t worker)
{
    uint32_t h1 = 2166136261u, h2 = 0x9E3779B9u;
    strike_hash_mix(&h1, &h2, p->str_D);
    strike_hash_mix(&h1, &h2, (uint32_t)p->str_b0);
    strike_hash_mix(&h1, &h2, (uint32_t)p->str_b1);
    strike_hash_mix(&h1, &h2, (uint32_t)p->str_c);
    strike_hash_mix(&h1, &h2, (uint32_t)p->str_da);
    strike_hash_mix(&h1, &h2, p->str_W);
    strike_hash_mix(&h1, &h2, p->str_P);
    strike_hash_mix(&h1, &h2, (uint32_t)p->str_wide | ((uint32_t)(uint16_t)p->c.str_click_q15 << 8));
    strike_hash_mix(&h1, &h2, (uint32_t)(uint16_t)p->c.str_eq_f | ((uint32_t)(uint16_t)p->c.str_eq_q << 16));
    strike_hash_mix(&h1, &h2, (uint32_t)(uint16_t)p->c.str_eq_k);
#if !LA_STRIKE_PULSE_ONLY
    strike_hash_mix(&h1, &h2, p->c.str_noise_n);
    strike_hash_mix(&h1, &h2, (uint32_t)(uint16_t)p->c.str_noise_q15 | ((uint32_t)(uint16_t)p->c.str_noise_k << 16));
    strike_hash_mix(&h1, &h2, p->c.str_noise_kd);
#endif
    h1 ^= h1 >> 16;
    h2 ^= h2 >> 15;
    uint32_t widx = worker & 1u;
    uint32_t slot = h1 & (LA_STRIKE_CACHE_N - 1u);
    uint32_t tag = (h2 ^ (h1 >> 7)) | 1u;
    if (g_strike_cache[widx][slot].tag == tag) {
        p->str_A = g_strike_cache[widx][slot].str_A;
        p->str_lfsr = 0xACE1u;
        p->str_nz1 = p->str_nz2 = 0;
        p->str_eqb = p->str_eql = 0;
        return;
    }

    uint32_t end = p->str_W + p->str_P + 1;
#if !LA_STRIKE_PULSE_ONLY
    if (p->c.str_noise_n > end) end = p->c.str_noise_n;
#endif
    if (p->c.str_eq_f) end += LA_STR_EQ_TAIL;
    p->str_lfsr = 0xACE1u;
    p->str_nz1 = p->str_nz2 = 0;
    p->str_eqb = p->str_eql = 0;
    /* the peak over the ring's last D + 2 samples (the rest of the ring is zero): of the samples as
     * the ring keeps them (clamped; 16-bit rings rounded), from the steps that wrote them. Before
     * step D the ring reads back only zeros (cold); a pre-run that ends by then writes nothing */
    uint32_t D = p->str_D, from = end > D + 2 ? end - (D + 2) : 0, pk = 256, i = 0;
    int put = end > D;
    const int with_noise = !LA_STRIKE_PULSE_ONLY;
    if (put) {
        for (; i < D; i++) strike_peak(p, &pk, string_step_x(p, 1, 1, with_noise), i >= from);
        for (; i < end; i++) strike_peak(p, &pk, string_step_x(p, 0, 1, with_noise), i >= from);
    } else
        for (; i < end; i++) strike_peak(p, &pk, string_step_x(p, 1, 0, with_noise), i >= from);
    uint64_t g = ((16000ull * 256) << 12) / pk;                               /* Q12 */
    if (g > (64u << 12)) g = 64u << 12;
    if (put) memset(p->str_buf, 0, LA_STR_MAX * sizeof(int16_t));
    p->str_w = p->str_n = 0;
    p->str_r1 = p->str_r2 = p->str_apx = p->str_apy = 0;
    memset(p->str_dx, 0, sizeof p->str_dx);
    memset(p->str_dy, 0, sizeof p->str_dy);
    p->str_A = (int32_t)(((int64_t)p->str_A * (int64_t)g) >> 12);
    g_strike_cache[widx][slot].tag = tag;
    g_strike_cache[widx][slot].str_A = p->str_A;
    p->str_lfsr = 0xACE1u;
    p->str_nz1 = p->str_nz2 = 0;
    p->str_eqb = p->str_eql = 0;
}

static void string_post_block(la_partial_t *p, int32_t *out, int32_t a, int32_t da_amp)
{
    if (p->c.str_hp_a) {
        int32_t hpa = p->c.str_hp_a;
#ifdef __PI32V2__
        __asm__("" : "+r"(hpa));
#endif
        const int hpn = p->c.str_hp_n;
        for (int k = 0; k < hpn; k++) {                                        /* static high-pass, 2 or 4 x 6 dB/oct */
            int32_t hx = p->str_hx[k], hy = p->str_hy[k];
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t ap = out[i];
                int32_t y = (int32_t)(((int64_t)hpa * (hy + ap - hx)) >> 15);
                hx = ap; hy = y; out[i] = y;
            }
            p->str_hx[k] = hx; p->str_hy[k] = hy;
        }
    }
    if (da_amp == 0) {
        int32_t g = CONV(p, tva_term(a));
        int32_t g_hi = g >> 15, g_lo = g & 0x7FFF;
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            int32_t s = out[i] >> 8;
            out[i] = s * g_hi + ((s * g_lo) >> 15);
        }
    } else {
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            a += da_amp;
            out[i] = la_mul_s17_sr15(out[i] >> 8, CONV(p, tva_term(a)));
        }
    }
}

/* 32-sample string block during excitation (str_n < exc_end). */
static __attribute__((noinline)) void string_render_exc(la_partial_t *p, int32_t *out, int32_t a, int32_t da_amp)
{
    uint32_t w = p->str_w, L = p->str_len, D = p->str_D;
    uint32_t ri = w >= D ? w - D : w + L - D;
    int32_t r1 = p->str_r1, r2 = p->str_r2;
    int32_t apx = p->str_apx, apy = p->str_apy;
    const int32_t b0 = p->str_b0, b1 = p->str_b1, c = p->str_c, da = p->str_da;
    const int wide = p->str_wide;
    int32_t *buf32 = (int32_t *)(void *)p->str_buf;
    int16_t *buf16 = p->str_buf;
    uint32_t n = p->str_n;
    const uint32_t pulse_end = p->str_W + p->str_P + 1;
    const uint32_t noise_n = p->c.str_noise_n;
    const int32_t eq_f = p->c.str_eq_f;
    const uint32_t end_base = noise_n > pulse_end ? noise_n : pulse_end;
    const uint32_t eq_end = end_base + LA_STR_EQ_TAIL;
    int32_t dx0 = p->str_dx[0], dx1 = p->str_dx[1];
    int32_t dy0 = p->str_dy[0], dy1 = p->str_dy[1];

    for (uint32_t i = 0; i < LA_BLOCK; i++) {
        int32_t r = wide ? buf32[ri] : ((int32_t)buf16[ri] << 8);
        if (++ri == L) ri = 0;
        int32_t y = (int32_t)(((int64_t)b0 * (r + r2) + (int64_t)b1 * r1 + (1 << 29)) >> 30);
        r2 = r1; r1 = r;
        int32_t fr = (int32_t)((((int64_t)c * (y - apy)) + (1 << 14)) >> 15) + apx;
        apx = y;
        int32_t disp = fr;
        if (da) {
            int32_t x = fr, o;
            o = (int32_t)(((int64_t)da * (x - dy0)) >> 15) + dx0; dx0 = x; dy0 = o; x = o;
            o = (int32_t)(((int64_t)da * (x - dy1)) >> 15) + dx1; dx1 = x; dy1 = o; x = o;
            disp = x;
        }
        int32_t ex = 0;
        uint32_t n_next = n;
        if (n < pulse_end) {
            int32_t e = string_pulse(p, n);
            if (p->str_P && n >= p->str_P) e -= string_pulse(p, n - p->str_P);
            ex += e * 256;
            n_next = n + 1;
        }
        if (n < noise_n) {
            uint32_t l = p->str_lfsr;
            l = (l >> 1) ^ (-(l & 1u) & 0x80200003u);
            p->str_lfsr = l;
            if (n == 0) {
                uint32_t a0 = (uint32_t)(int32_t)(((int64_t)p->str_A * p->c.str_noise_q15) >> 15);
                p->str_nqa = a0 / noise_n; p->str_nra = a0 % noise_n;
                p->str_nq = a0; p->str_nr = 0;
                p->str_nk = (uint32_t)p->c.str_noise_k << 15;
            }
            int32_t amp = (int32_t)p->str_nq;
            {
                uint32_t fade_q = p->str_nq - p->str_nqa, fade_r = p->str_nr;
                if (fade_r < p->str_nra) { fade_r += noise_n; fade_q--; }
                p->str_nq = fade_q; p->str_nr = fade_r - p->str_nra;
            }
            int32_t z = (int32_t)(((int64_t)(int16_t)(l >> 16) * amp) >> 7);
            int32_t nk = p->c.str_noise_k;
            if (p->c.str_noise_kd) {
                nk = (int32_t)(p->str_nk >> 15);
                p->str_nk = (uint32_t)(((uint64_t)p->str_nk * p->c.str_noise_kd) >> 30);
            }
            p->str_nz1 += (int32_t)(((int64_t)(z - p->str_nz1) * nk) >> 15);
            p->str_nz2 += (int32_t)(((int64_t)(p->str_nz1 - p->str_nz2) * nk) >> 15);
            ex += p->str_nz2;
            if (n >= pulse_end) n_next = n + 1;
        }
        if (eq_f && n < eq_end) {
            int32_t eq_q = p->c.str_eq_q;
            int32_t hp = ex - p->str_eql - (int32_t)(((int64_t)eq_q * p->str_eqb) >> 14);
            p->str_eqb += (int32_t)(((int64_t)eq_f * hp) >> 15);
            p->str_eql += (int32_t)(((int64_t)eq_f * p->str_eqb) >> 15);
            ex += (int32_t)(((((int64_t)p->str_eqb * eq_q) >> 14) * p->c.str_eq_k) >> 12);
            if (n >= end_base) n_next = n + 1;
        }
        n = n_next;
        int32_t ap = disp + ex;
        if (ap >= -512 && ap <= 512) ap = 0;
        apy = da ? fr + (ap - disp) : ap;
        int32_t v = ap;
        if (v > 32767 * 256) v = 32767 * 256;
        if (v < -32768 * 256) v = -32768 * 256;
        if (wide) buf32[w] = v; else buf16[w] = (int16_t)((v + 128) >> 8);
        if (++w == L) w = 0;
        out[i] = ap;
    }
    p->str_w = w; p->str_n = n;
    p->str_r1 = r1; p->str_r2 = r2;
    p->str_apx = apx; p->str_apy = apy;
    if (da) {
        p->str_dx[0] = dx0; p->str_dx[1] = dx1;
        p->str_dy[0] = dy0; p->str_dy[1] = dy1;
    }
    string_post_block(p, out, a, da_amp);
}

/* Compact steady-state 32-sample string block (excitation finished: str_n >= exc_end). */
static __attribute__((noinline)) void string_render_steady(la_partial_t *p, int32_t *out, int32_t a, int32_t da_amp)
{
    uint32_t w = p->str_w, L = p->str_len, D = p->str_D;
    uint32_t ri = w >= D ? w - D : w + L - D;
    int32_t r1 = p->str_r1, r2 = p->str_r2;
    int32_t apx = p->str_apx, apy = p->str_apy;
    const int32_t b0 = p->str_b0, b1 = p->str_b1, c = p->str_c, da = p->str_da;
    const int wide = p->str_wide;
    int32_t *buf32 = (int32_t *)(void *)p->str_buf;
    int16_t *buf16 = p->str_buf;
    const int fuse_g = (da_amp == 0 && !p->c.str_hp_a);
    int32_t g_const = fuse_g ? CONV(p, tva_term(a)) : 0;
#ifdef __PI32V2__
    __asm__("" : "+r"(g_const));
#endif

    if (da) {
        int32_t dx0 = p->str_dx[0], dx1 = p->str_dx[1];
        int32_t dy0 = p->str_dy[0], dy1 = p->str_dy[1];
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            int32_t r = wide ? buf32[ri] : ((int32_t)buf16[ri] << 8);
            if (++ri == L) ri = 0;
            int32_t y = (int32_t)(((int64_t)b0 * (r + r2) + (int64_t)b1 * r1 + (1 << 29)) >> 30);
            r2 = r1; r1 = r;
            int32_t fr = (int32_t)((((int64_t)c * (y - apy)) + (1 << 14)) >> 15) + apx;
            apx = y;
            int32_t x = fr, o;
            o = (int32_t)(((int64_t)da * (x - dy0)) >> 15) + dx0; dx0 = x; dy0 = o; x = o;
            o = (int32_t)(((int64_t)da * (x - dy1)) >> 15) + dx1; dx1 = x; dy1 = o; x = o;
            int32_t ap = (x >= -512 && x <= 512) ? 0 : x;
            apy = fr + (ap - x);
            int32_t v = ap;
            if (v > 32767 * 256) v = 32767 * 256;
            if (v < -32768 * 256) v = -32768 * 256;
            if (wide) buf32[w] = v; else buf16[w] = (int16_t)((v + 128) >> 8);
            if (++w == L) w = 0;
            out[i] = fuse_g ? (int32_t)(((int64_t)(ap >> 8) * g_const) >> 15) : ap;
        }
        p->str_dx[0] = dx0; p->str_dx[1] = dx1;
        p->str_dy[0] = dy0; p->str_dy[1] = dy1;
    } else {
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            int32_t r = wide ? buf32[ri] : ((int32_t)buf16[ri] << 8);
            if (++ri == L) ri = 0;
            int32_t y = (int32_t)(((int64_t)b0 * (r + r2) + (int64_t)b1 * r1 + (1 << 29)) >> 30);
            r2 = r1; r1 = r;
            int32_t ap = (int32_t)((((int64_t)c * (y - apy)) + (1 << 14)) >> 15) + apx;
            apx = y;
            if (ap >= -512 && ap <= 512) ap = 0;
            apy = ap;
            int32_t v = ap;
            if (v > 32767 * 256) v = 32767 * 256;
            if (v < -32768 * 256) v = -32768 * 256;
            if (wide) buf32[w] = v; else buf16[w] = (int16_t)((v + 128) >> 8);
            if (++w == L) w = 0;
            out[i] = fuse_g ? (int32_t)(((int64_t)(ap >> 8) * g_const) >> 15) : ap;
        }
    }
    p->str_w = w;
    p->str_r1 = r1; p->str_r2 = r2;
    p->str_apx = apx; p->str_apy = apy;
    if (!fuse_g) string_post_block(p, out, a, da_amp);
}

/* GM: the formant stage of a partial (its glottal tilt, then the bank: parallel band-passes or
 * series resonators) */
static void formant_block(la_partial_t *p, int32_t *out);

void la_partial_formant(la_partial_t *p, int32_t *out)
{
    formant_block(p, out);
}

static void formant_block(la_partial_t *p, int32_t *out)
{
    /* GM: three parallel formant band-passes (unity peak), weighted sum.
     * Hoist all 16-bit coefficient loads before the sample loops so no h[] load
     * sits next to a 64-bit multiply (Felucca CPU.md). */
    const la_partial_c *c = &p->c;
    const int32_t tilt_k = c->fm_tilt_k;
    int32_t fg[3], fa1[3], fa2[3], fgain[3];
    for (int k = 0; k < 3; k++) {
        fg[k] = c->fm_g[k]; fa1[k] = c->fm_a1[k]; fa2[k] = c->fm_a2[k]; fgain[k] = c->fm_gain[k];
    }
    if (tilt_k && !c->noise) {
        /* the source's glottal tilt: a one-pole low-pass (state Q8) before the formants (not the
         * breath: aspiration is not shaped by the voice source) */
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            p->fm_tilt += (int32_t)(((int64_t)(((int64_t)out[i] << 8) - p->fm_tilt) * tilt_k) >> 15);
            out[i] = p->fm_tilt >> 8;
        }
    }
    if (c->fm_mode >= 2) {
        /* series all-pole resonators (unity at DC), then the output gain; mode 3: F3 a
         * parallel band-pass on top. States Q8, held to +-2^30 (the peaks multiply) */
        int ns = c->fm_mode == 2 ? 3 : 2;
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            int32_t x = out[i];
            int32_t v = x << 8;
            for (int k = 0; k < ns; k++) {
                int64_t y = ((int64_t)fg[k] * v - (int64_t)fa1[k] * p->fm_y1[k]
                             - (int64_t)fa2[k] * p->fm_y2[k]) >> 14;
                if (y > (1 << 30)) y = 1 << 30;
                if (y < -(1 << 30)) y = -(1 << 30);
                p->fm_y2[k] = p->fm_y1[k];
                p->fm_y1[k] = (int32_t)y;
                v = (int32_t)y;
            }
            int32_t acc = (int32_t)(((int64_t)v * fgain[0]) >> 20);
            if (ns == 2) {
                int64_t y = (((int64_t)fg[2] * (x - p->fm_x2) << 8) - (int64_t)fa1[2] * p->fm_y1[2]
                             - (int64_t)fa2[2] * p->fm_y2[2]) >> 14;
                p->fm_y2[2] = p->fm_y1[2];
                p->fm_y1[2] = (int32_t)y;
                acc += (int32_t)((y * fgain[2]) >> 20);
            }
            p->fm_x2 = p->fm_x1;
            p->fm_x1 = x;
            out[i] = acc;
        }
    } else {
        int32_t dx[LA_BLOCK], acc[LA_BLOCK];
        int32_t x1 = p->fm_x1, x2 = p->fm_x2;
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            int32_t x = out[i];
            dx[i] = x - x2;
            x2 = x1;
            x1 = x;
            acc[i] = 0;
        }
        p->fm_x1 = x1; p->fm_x2 = x2;
        for (int k = 0; k < 3; k++) {
            /* states carry 8 fraction bits: narrow bands have input gains near
             * 0.007, which rounded small signals to nothing (soft notes died) */
            int32_t g8 = fg[k] << 8;
            int32_t a1 = fa1[k], a2 = fa2[k], gain = fgain[k];
            int32_t y1 = p->fm_y1[k], y2 = p->fm_y2[k];
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t y = (int32_t)(((int64_t)g8 * dx[i] - (int64_t)a1 * y1 - (int64_t)a2 * y2) >> 14);
                y2 = y1; y1 = y;
                acc[i] += (int32_t)(((int64_t)y * gain) >> 20);
            }
            p->fm_y1[k] = y1; p->fm_y2[k] = y2;
        }
        memcpy(out, acc, sizeof acc);
    }
}

int la_partial_render(la_partial_t *p, const la_part_mod_t *m, int32_t *out)
{
    if (!p->alive) return 0;
    if (p->aborting == 2) { p->alive = 0; return 0; }           /* cut after reaching the floor */
    int32_t a_target;
    control_tick(p, m, &a_target);
    if (!p->alive) return 0;

    if (!p->amp_init) { p->amp = a_target; p->amp_init = 1; }
    int32_t a = p->amp, da = (a_target - a) / (int32_t)LA_BLOCK;
    const int32_t a0 = a;
    if (p->c.type == LA_PT_STRING) {
        string_block(p, m->share_str_A, m->worker);
        if (p->alive) {
            uint32_t exc_end = p->str_W + p->str_P + 1;
            if (p->c.str_noise_n > exc_end) exc_end = p->c.str_noise_n;
            if (p->c.str_eq_f) exc_end += LA_STR_EQ_TAIL;
            if (p->str_n >= exc_end)
                string_render_steady(p, out, a, da);
            else
                string_render_exc(p, out, a, da);
        } else {
            memset(out, 0, LA_BLOCK * sizeof(int32_t));
        }
    } else if (p->c.type == LA_PT_SYNTH && p->c.noise && p->c.nz_blue) {
        /* blue noise without formants (waveform bit 3): white xorshift32, first-differenced, as the
         * voices' breath (Halo Pad's air) */
        uint32_t l = p->nz_lfsr ? p->nz_lfsr : 0x1F3D5B79u;
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            a += da;
            l ^= l << 13;
            l ^= l >> 17;
            l ^= l << 5;
            int32_t x = (int16_t)(l >> 16);
            int32_t y = (x - p->nz_lp) >> 1;                                 /* 0 dB at 8 kHz (fs / 4) */
            p->nz_lp = x;
            out[i] = la_mul_s17_sr15(y, CONV(p, tva_term(a)));
        }
        p->nz_lfsr = l;
    } else if (p->c.type == LA_PT_SYNTH && p->c.noise && p->c.vowel && p->c.fm_breath) {
        /* breath (a bank with vowel_breath): white noise, an independent xorshift32 sample each step
         * (the LFSR below moves one bit per sample, so its 16-bit reads overlap: coloured, peaky
         * around 0.7-1.5 kHz), first-differenced (+6 dB/octave: the energy up at F2, F3, not
         * ringing F1), then the formants (not the tilt) */
        uint32_t l = p->nz_lfsr ? p->nz_lfsr : 0x1F3D5B79u;
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            a += da;
            l ^= l << 13;
            l ^= l >> 17;
            l ^= l << 5;
            int32_t x = (int16_t)(l >> 16);
            int32_t y = (x - p->nz_lp) * 2;                                  /* +12 dB: the formants pass little of it */
            p->nz_lp = x;
            out[i] = la_mul_s17_sr15(y, CONV(p, tva_term(a)));
        }
        p->nz_lfsr = l;
        formant_block(p, out);
    } else if (p->c.type == LA_PT_SYNTH && p->c.noise == 5) {
        /* Minnaert liquid micro-bubble resonator: sparse random soft impulses into a
         * high-Q Chamberlin SVF across a wide 2-octave pitch range with subtle upward
         * pitch drift (~+1.5 st) for organic babbling-stream tonal texture (0 B SRAM) */
        uint32_t l = p->nz_lfsr ? p->nz_lfsr
                   : (0x1F3D5B79u ^ ((uint32_t)p->c.c_base * 40503u) ^ ((uint32_t)p->c.pitch * 2654435761u)
                                  ^ ((uint32_t)p->c.pw * 2246822519u));
        if (!l) l = 0x1F3D5B79u;
        int32_t f = p->nz_f;
        int32_t q = p->c.nz_damp_q14 >> 2;
        if (q < 256) q = 256;
        int32_t lp = p->nz_lp, bp = p->nz_bp;
        uint32_t cnt = p->phase;
        uint32_t f_scale = p->res_phase ? p->res_phase : 256u;
        uint32_t thresh = ((uint32_t)p->c.pw + 2u) * 12u;
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            a += da;
            l ^= l << 13;
            l ^= l >> 17;
            l ^= l << 5;
            if ((l & 0xFFFFFu) < thresh) {
                int32_t hit = 14000 + (int32_t)(((l >> 21) & 0x7FFu) * 8u);
                bp += (l & 0x100000u) ? hit : -hit;
                if (bp > 32767) bp = 32767;
                if (bp < -32768) bp = -32768;
                uint32_t r_p = ((l >> 21) ^ (l >> 10)) & 0x7FFu;
                f_scale = 112u + ((r_p * 384u) >> 11); /* ~0.44x..1.94x (>2 octaves) */
                cnt = 0;
            } else if ((++cnt & 31u) == 0 && f_scale < 520u) {
                f_scale++; /* subtle natural Minnaert upward bubble drift */
            }
            int32_t fe = (int32_t)((f * (int32_t)f_scale) >> 8);
            if (fe > 42000) fe = 42000;
            lp += (int32_t)(((int64_t)fe * bp) >> 15);
            int32_t hp = -lp - (int32_t)(((int64_t)q * bp) >> 14);
            bp += (int32_t)(((int64_t)fe * hp) >> 15);
            if (bp > (1 << 20)) bp = 1 << 20;
            if (bp < -(1 << 20)) bp = -(1 << 20);
            if (lp > (1 << 20)) lp = 1 << 20;
            if (lp < -(1 << 20)) lp = -(1 << 20);
            int32_t y = bp;
            if (y > 32767) y = 32767;
            if (y < -32768) y = -32768;
            out[i] = la_mul_s17_sr15(y, CONV(p, tva_term(a)));
        }
        p->nz_lfsr = l;
        p->nz_lp = lp;
        p->nz_bp = bp;
        p->phase = cnt;
        p->res_phase = f_scale;
    } else if (p->c.type == LA_PT_SYNTH && p->c.noise == 4) {
        /* stochastic crisp hand-clap / raindrop burst generator: random sharp-attack,
         * fast-decay impulses with wide +-12 st per-hit formant pitch variation (0 B SRAM) */
        uint32_t l = p->nz_lfsr ? p->nz_lfsr
                   : (0x1F3D5B79u ^ ((uint32_t)p->c.c_base * 40503u) ^ ((uint32_t)p->c.pitch * 2654435761u)
                                  ^ ((uint32_t)p->c.pw * 2246822519u));
        if (!l) l = 0x1F3D5B79u;
        int32_t f = p->nz_f, q = p->c.nz_damp_q14;
        int32_t lp = p->nz_lp, bp = p->nz_bp;
        int32_t env = (int32_t)p->phase;
        uint32_t f_scale = p->res_phase ? p->res_phase : 256u;
        uint32_t thresh = ((uint32_t)p->c.pw + 2u) * 12u;
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            a += da;
            l ^= l << 13;
            l ^= l >> 17;
            l ^= l << 5;
            if ((l & 0xFFFFFu) < thresh) {
                int32_t hit = 14000 + (int32_t)(((l >> 21) & 0x7FFu) * 9u);
                env = hit > env ? hit : env + (hit >> 2);
                if (env > 32767) env = 32767;
                uint32_t r_p = ((l >> 21) ^ (l >> 10)) & 0x7FFu;
                f_scale = 128u + ((r_p * 383u) >> 11); /* 0.5x..2.0x (+-12 st per hit) */
            }
            env -= (env * 3 + 1023) >> 10;
            int32_t x = (((int32_t)l >> 16) * env) >> 15;
            int32_t fe = (int32_t)((f * (int32_t)f_scale) >> 8);
            if (fe > 48000) fe = 48000;
            lp += (int32_t)(((int64_t)fe * bp) >> 15);
            int32_t hp = x - lp - (int32_t)(((int64_t)q * bp) >> 14);
            bp += (int32_t)(((int64_t)fe * hp) >> 15);
            if (bp > (1 << 22)) bp = 1 << 22;
            if (bp < -(1 << 22)) bp = -(1 << 22);
            if (lp > (1 << 22)) lp = 1 << 22;
            if (lp < -(1 << 22)) lp = -(1 << 22);
            int32_t y = (int32_t)(((int64_t)bp * q) >> 13);
            if (y > 32767) y = 32767;
            if (y < -32768) y = -32768;
            out[i] = la_mul_s17_sr15(y, CONV(p, tva_term(a)));
        }
        p->nz_lfsr = l;
        p->nz_lp = lp;
        p->nz_bp = bp;
        p->phase = (uint32_t)env;
        p->res_phase = f_scale;
    } else if (p->c.type == LA_PT_SYNTH && p->c.noise >= 2) {
        /* true xorshift32 white noise -> Chamberlin SVF (2 = 12 dB/oct LP, 3 = BP) */
        uint32_t l = p->nz_lfsr ? p->nz_lfsr
                   : (0x1F3D5B79u ^ ((uint32_t)p->c.c_base * 40503u) ^ ((uint32_t)p->c.pitch * 2654435761u));
        if (!l) l = 0x1F3D5B79u;
        int32_t f = p->nz_f, q = p->c.nz_damp_q14;
        int32_t lp = p->nz_lp, bp = p->nz_bp;
        int is_bp = (p->c.noise == 3);
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            a += da;
            l ^= l << 13;
            l ^= l >> 17;
            l ^= l << 5;
            int32_t x = (int32_t)l >> 16;
            lp += (int32_t)(((int64_t)f * bp) >> 15);
            int32_t hp = x - lp - (int32_t)(((int64_t)q * bp) >> 14);
            bp += (int32_t)(((int64_t)f * hp) >> 15);
            if (bp > (1 << 22)) bp = 1 << 22;
            if (bp < -(1 << 22)) bp = -(1 << 22);
            if (lp > (1 << 22)) lp = 1 << 22;
            if (lp < -(1 << 22)) lp = -(1 << 22);
            int32_t y = is_bp ? (int32_t)(((int64_t)bp * q) >> 14) : lp;
            if (y > 32767) y = 32767;
            if (y < -32768) y = -32768;
            out[i] = la_mul_s17_sr15(y, CONV(p, tva_term(a)));
        }
        p->nz_lfsr = l;
        p->nz_lp = lp;
        p->nz_bp = bp;
    } else if (p->c.type == LA_PT_SYNTH && p->c.noise) {
        /* noise partial: 32-bit LFSR into a Chamberlin band-pass (unity peak: bp x 1/Q) */
        uint32_t l = p->nz_lfsr ? p->nz_lfsr : 0x1F3D5B79u;
        int32_t f = p->nz_f, q = p->c.nz_damp_q14;
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            a += da;
            l = (l >> 1) ^ (-(l & 1u) & 0x80200003u);
            int32_t x = (int16_t)(l >> 16);
            p->nz_lp += (int32_t)(((int64_t)f * p->nz_bp) >> 15);
            int32_t hp = x - p->nz_lp - (int32_t)(((int64_t)q * p->nz_bp) >> 14);
            p->nz_bp += (int32_t)(((int64_t)f * hp) >> 15);
            if (p->nz_bp > (1 << 22)) p->nz_bp = 1 << 22;
            if (p->nz_bp < -(1 << 22)) p->nz_bp = -(1 << 22);
            int32_t y = (int32_t)(((int64_t)p->nz_bp * q) >> 14);
            if (y > 32767) y = 32767;
            if (y < -32768) y = -32768;
            out[i] = la_mul_s17_sr15(y, CONV(p, tva_term(a)));
        }
        p->nz_lfsr = l;
    } else if (p->c.type == LA_PT_SYNTH) {
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            a += da;
            out[i] = synth_sample(p, tva_term(a));
        }
        if (p->c.vowel && !m->defer_formant) formant_block(p, out);
    } else {
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            a += da;
            out[i] = p->alive ? pcm_sample(p, m->bank, tva_term(a)) : 0;
        }
    }
    if (p->c.dc_block && (p->c.type == LA_PT_STRING || (p->c.type == LA_PT_SYNTH && !p->c.noise))) {
        int32_t A0 = CONV(p, tva_term(a0)), A1 = CONV(p, tva_term(a_target));
        if (m->defer_dcb) {
            p->dcb_A0 = A0;
            p->dcb_A1 = A1;
        } else {
            la_partial_dc_block(p, out, A0, A1);
        }
    }
    p->amp = a_target;
    return 1;
}

/* GM hybrid DC removal + quarter-pitch one-pole high-pass (may be run once per
 * summed voice pair when defer_dcb is set). */
void la_partial_qx_prepare(la_partial_t *p, const la_bank_t *bank)
{
    if (!p->alive || p->c.type != LA_PT_PCM || p->qx_on || !bank || !p->c.wave) return;
    const la_wave_t *w = p->c.wave;
    if (w->codec != LA_CODEC_QOAX) return;
    if (!w->loop_len && (p->pcm_pos >> 16) >= w->length) return;
    la_qx_rd_t *r = la_qx_rd_alloc();
    if (!r) return;
    la_qx_rd_start(r, bank->code + w->offset, w->length, w->loop_len ? w->loop_start : w->length,
                   la_bank_qx_snap(bank, w));
    p->qx = r;
    p->qx_on = 1;
}

void la_partial_dc_block(la_partial_t *p, int32_t *out, int32_t A0, int32_t A1)
{
    /* Remove envelope-proportional DC (off-centre pulse / PW saw) plus a per-sample
     * f0/4 high-pass. Drive dcb_ratio from the 32 kHz low-passed residual (lp) with
     * slow integral gain (1/256 per 1 ms block) rather than raw 1 ms block sums so
     * mid-band notes (250-750 Hz) never fold a 1000 Hz - f0 mirror alias into audio. */
    int32_t r = p->dcb_ratio;
    int32_t dc0 = (int32_t)(((int64_t)r * A0) >> 16);
    int32_t dc1 = (int32_t)(((int64_t)r * A1) >> 16);
    int32_t ddc = dc1 - dc0;
    int32_t kh = (int32_t)(((uint64_t)p->inc * 51472u) >> 32);
    if (kh < 32) kh = 32;
#ifdef __PI32V2__
    __asm__("" : "+r"(kh));
#endif
    int32_t lp = p->dcb_lp;
    int32_t lp_sum = 0;
    if (ddc == 0) {
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            int32_t o = out[i] - dc0;
            lp += (int32_t)(((int64_t)((o << 8) - lp) * kh) >> 15);
            int32_t l = lp >> 8;
            lp_sum += l;
            out[i] = o - l;
        }
    } else {
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            int32_t dc = dc0 + ((ddc * (int32_t)i) >> LA_BLOCK_BITS);
            int32_t o = out[i] - dc;
            lp += (int32_t)(((int64_t)((o << 8) - lp) * kh) >> 15);
            int32_t l = lp >> 8;
            lp_sum += l;
            out[i] = o - l;
        }
    }
    p->dcb_lp = lp;
    int32_t a_avg = (A0 + A1) >> 1;
    if (a_avg > 4) {
        int32_t l_clamped = lp_sum;
        if (l_clamped > (1 << 24)) l_clamped = 1 << 24;
        if (l_clamped < -(1 << 24)) l_clamped = -(1 << 24);
        int32_t step = (l_clamped << 3) / a_avg;              /* ((lp_avg << 16) / a_avg) * (128 / 32768) */
        if (step > 1024) step = 1024;
        if (step < -1024) step = -1024;
        int32_t r1 = r + step;
        if (r1 > (4 << 16)) r1 = 4 << 16;
        if (r1 < -(4 << 16)) r1 = -(4 << 16);
        p->dcb_ratio = r1;
    }
}
