/* Timbre compiler following the clean-room LA32 behaviour specification
 * (docs/adr/0004-la32-behaviour-spec.md). The formulas are the documented
 * ones; constants come from tables/la_tables.h (la32_*). */
#include <string.h>
#include "la_timbre.h"
#include "mt32_presets.h"
#include "la_osc.h"

/* GM vowel formants (Hz, Hz, Q12 gain), a mixed-voice ensemble average;
 * bandwidths narrowed for the hybrid choir (round 3: "formants too weak"), with
 * 6 dB makeup gain for the energy the narrower bands remove */
/* banks whose formants fade as f0 rises through them: sung vowels 1-4, the formant voices 9-15;
 * not the instrument EQs (5-8) nor the prototype's banks (16, 17) */
#define LA_VOWEL_SUNG(v) ((v) <= 4 || ((v) >= 9 && (v) <= 15))   /* (16, 17: the prototype has no f0 fade) */

/* bandwidth flag: the band as given, not widened at high notes */
#define LA_FM_EXACT 0x8000u

static const uint16_t vowel_tab[LA_GM_VOWELS][3][3] = {
    { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } },
    { { 730, 70, 8192 }, { 1090, 90, 6000 }, { 2650, 220, 6600 } },     /* ah (F3: the singers' formant region) */
    { { 330, 55, 8192 },  { 870, 70, 3000 },  { 2500, 220, 3000 } },    /* oo */
    { { 290, 50, 8192 },  { 2250, 100, 4000 }, { 2900, 140, 2600 } },   /* ee */
    { { 520, 60, 8192 },  { 900, 80, 4800 },  { 2400, 140, 1600 } },    /* oh */
    { { 1150, 900, 8192 }, { 2300, 1300, 5500 }, { 380, 450, 2600 } },  /* "brass": a presence hump (hybrid trumpet) */
    /* round 9, fitted spectral envelopes (tools/gm_formant_eq.py): the SC-55's harmonic
     * spectrum over ours at keys 36/60/84, with the level change across those keys held
     * to a few dB (the level stage cannot undo more); the zeros at DC thin the fundamental */
    { { 3618, 2271, 6957 }, { 1752, 1706, 4220 }, { 704, 785, 3351 } },  /* trombone */
    { { 936, 772, 4031 }, { 262, 812, 2721 }, { 16066, 1595, 1525 } },  /* tuba */
    { { 4509, 1992, 10088 }, { 1394, 1402, 5578 }, { 136, 656, 2269 } },  /* tenor sax */
    { { 554, 110, 4888 }, { 754, 38, 3783 }, { 2931, 755, 3624 } },        /* choir aahs, fitted on a key sweep (tools/gm_vowel_fit.py) */
    { { 300, 70, 1502 }, { 870, 90, 996 }, { 2240, 160, 15385 } },  /* vowel 10: the listener's Synth Voice spec (round 12c, tools/gm_formant_voice.py; experiments only) */
    /* 11-13, experiments (round 12e): the Choir Aahs spec, 600 / 900 / 2410 Hz, in three topologies
     * (vowel_mode); the gains are written by tools/gm_topology.py */
    { { 600, 80 | LA_FM_EXACT, 2867 }, { 900, 90 | LA_FM_EXACT, 3277 }, { 2410, 150 | LA_FM_EXACT, 1843 } },  /* vowel 11: parallel, F2 negated */
    { { 600, 80 | LA_FM_EXACT, 284 }, { 900, 90 | LA_FM_EXACT, 0 }, { 2410, 150 | LA_FM_EXACT, 0 } },  /* vowel 12: cascade */
    { { 600, 80 | LA_FM_EXACT, 304 }, { 900, 90 | LA_FM_EXACT, 0 }, { 2410, 150 | LA_FM_EXACT, 1843 } },  /* vowel 13: cascade F1 F2, parallel F3: Choir Aahs (round 12f, the listener's pick of three) */
    { { 300, 70 | LA_FM_EXACT, 832 }, { 870, 90 | LA_FM_EXACT, 0 }, { 2240, 160 | LA_FM_EXACT, 614 } },  /* vowel 14: cascade F1 F2, parallel F3: Synth Voice to the listener's spec (experiments) */
    { { 300, 70 | LA_FM_EXACT, 2458 }, { 870, 90 | LA_FM_EXACT, 492 }, { 2240, 160 | LA_FM_EXACT, 614 } },  /* vowel 15: parallel, F2 negated: Synth Voice to the listener's spec (experiments) */
    /* 16, 17 (round 12g): the listener's prototype ("Choir Formant and LA Synth Lab", preset 2, Quick
     * Fix Klatt): soprano tables, F3 gain 0.80, gains x 1.15 (its bank trim), a 600 Hz tilt, no f0 fade */
    { { 520, 70, 4710 }, { 940, 80, 5652 }, { 2850, 135, 5652 } },  /* vowel 16: soprano "oh": Synth Voice, Voice Oohs (round 13) */
    { { 800, 80, 4710 }, { 1350, 95, 5652 }, { 2950, 140, 5652 } },  /* vowel 17: soprano "ah": Choir Aahs (round 13) */
    { { 520, 70, 2355 }, { 940, 80, 2826 }, { 2850, 135, 2826 } },  /* vowel 18: vowel 16 at half the gains: Halo Pad's "oh" (round 21) */
    /* 19-21: reed instrument nasal formant EQs (no f0 fade; zeros at DC cut fundamental) */
    { { 820, 320, 9000 },  { 2450, 550, 8500 }, { 4400, 950, 7000 } },  /* vowel 19: Harmonica nasal reed EQ */
    { { 1180, 260, 11000 }, { 2300, 420, 6000 }, { 3800, 800, 4500 } }, /* vowel 20: Bagpipe chanter nasal EQ */
    { { 680, 620, 8500 },  { 1750, 720, 7200 }, { 3600, 1200, 8800 } }, /* vowel 21: Accordion Fr musette reed EQ */
};

/* topology per bank: 0 parallel band-passes (gain each); 1 parallel with F2 negated (between
 * two peaks same-sign band-passes cancel: a 16 dB hole between 600 and 900 Hz); 2 three
 * all-pole resonators in series, unity at DC (gain 0: the output's); 3 F1 and F2 in series
 * (gain 0) plus a parallel F3 band-pass (gain 2) */
static const uint8_t vowel_mode[LA_GM_VOWELS] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 3, 1, 1, 1, 1, 0, 0, 0 };

/* the source's one-pole low-pass before the formants, Q15 (1 - e^(-2 pi f / 32000); 0 none): 600 Hz for 16, 17 */
/* noise partials through the formants (breath), per bank: the prototype's banks 16, 17 */
static const uint8_t vowel_breath[LA_GM_VOWELS] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0 };

static const int16_t vowel_tilt_k[LA_GM_VOWELS] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3642, 3642, 3642, 0, 0, 0 };

/* band-pass with zeros at DC and Nyquist, unity peak (Q14 coefficients) */
static void formant_coeffs(uint16_t hz, uint16_t bw, int16_t *a1, int16_t *a2, int16_t *g)
{
    /* r = exp(-pi bw / fs), theta = 2 pi hz / fs; a1 = -2 r cos theta, a2 = r^2, g = (1 - r^2) / 2 */
    la_log_t lr = -(la_log_t)((int64_t)bw * 2376);                           /* -pi log2(e) bw / 32000, Q24 */
    uint32_t r_q30 = la_gain_q30(lr);
    int32_t r_q14 = (int32_t)(r_q30 >> 16);
    uint32_t th = (uint32_t)(((uint64_t)hz << 32) / 32000u);
    int32_t c = la_sine_read(th + 0x40000000u);                               /* cos theta, Q15 */
    int32_t r2 = (r_q14 * r_q14) >> 14;
    *a1 = (int16_t)(-((2 * r_q14 * c) >> 15));
    *a2 = (int16_t)r2;
    *g  = (int16_t)((16384 - r2) / 2);
}

/* resonance decay step k per group of four RESONANCE values */
static const uint8_t res_decay_k[8] = { 31, 16, 12, 8, 5, 3, 2, 1 };

#define S LA_PT_SYNTH
#define P LA_PT_PCM

const la_structure_t la_structures[13] = {
    { S, S, LA_PAIR_MIX },      /* 1  */
    { S, S, LA_PAIR_RING_P1 },  /* 2  */
    { P, S, LA_PAIR_MIX },      /* 3  */
    { P, S, LA_PAIR_RING_P1 },  /* 4  */
    { S, P, LA_PAIR_RING_P1 },  /* 5  */
    { P, P, LA_PAIR_MIX },      /* 6  */
    { P, P, LA_PAIR_RING_P1 },  /* 7  */
    { S, S, LA_PAIR_STEREO },   /* 8  */
    { P, P, LA_PAIR_STEREO },   /* 9  */
    { S, S, LA_PAIR_RING },     /* 10 */
    { P, S, LA_PAIR_RING },     /* 11 */
    { S, P, LA_PAIR_RING },     /* 12 */
    { P, P, LA_PAIR_RING },     /* 13 */
};

#undef S
#undef P

#define LOG2_440_Q24   147326769       /* log2(440) in Q8.24 */
#define LOG2_8200_Q24  218127434       /* log2(8200) in Q8.24 */

static uint32_t clamp_u(uint32_t v, uint32_t hi) { return v > hi ? hi : v; }

/* Duration in control ticks (1 ms) for a time value T in Q8 (fractional
 * after key or velocity adjustment) under a time-law table in microseconds.
 * Each +8 doubles, so fractional steps interpolate geometrically. */
static uint32_t law_ticks(const uint32_t *table_us, int32_t t_q8)
{
    if (t_q8 <= 0) return 0;
    if (t_q8 >= 100 * 256) return (table_us[100] + 500) / 1000;
    int32_t ti = t_q8 >> 8, tf = t_q8 & 255;
    uint64_t us;
    if (ti == 0) {
        us = ((uint64_t)table_us[1] * (uint32_t)tf) / 256;
    } else {
        us = table_us[ti];
        if (tf) {
            uint32_t m = la_exp2_u32((la_log_t)(((int64_t)tf << 24) / (256 * 8)) + (16 << 24));   /* Q16, slow path */
            us = (us * m) >> 16;
        }
    }
    uint64_t ticks = (us + 500) / 1000;
    return (uint32_t)(ticks > 65000 ? 65000 : ticks);
}

static uint16_t ticks16(uint32_t t) { return (uint16_t)(t > 65000 ? 65000 : t); }

/* Time keyfollow: (key - 60) / 2^(5 - kf) steps, Q8 */
static int32_t tkf_steps_q8(uint8_t kf, int32_t key)
{
    if (kf > 4) kf = 4;
    return ((key - 60) / (1 << (5 - kf))) * 256;                            /* whole steps */
}

/* Segment duration: the time law, but the ramp has a minimum speed of about
 * 1.1 units per second, so a step of D units ends within D x 910 ms; a zero
 * step lasts at most 1024 ms (documented values). */
static uint16_t seg_ticks(int32_t t_q8, int32_t delta_units)
{
    if (t_q8 <= 0) return 0;
    uint32_t ticks = law_ticks(la32_tva_time_us, t_q8);
    int32_t d = delta_units < 0 ? -delta_units : delta_units;
    uint32_t cap = d == 0 ? 1024u : (uint32_t)d * 910u;
    return ticks16(ticks < cap ? ticks : cap);
}

/* Keys past the bias point X = 33 + (point & 63): ">X" (point >= 64) above X, "<X" below. */
static int32_t bias_keys(uint8_t point, int32_t key)
{
    int32_t x = 33 + (point & 63);
    if (point >= 64) return key > x ? key - x : 0;
    return key < x ? x - key : 0;
}

static la_log_t release_slope_per_tick(uint8_t t5)
{
    la_log_t s = (la_log_t)(((int64_t)la32_rel_units_q8[clamp_u(t5, 100)] * LA_UNIT) / (256 * 1000));
    return s < 1 ? 1 : s;
}

/* --- pitch --------------------------------------------------------------- */

static la_log_t key_pitch(uint8_t kf_index, int32_t key)
{
    int32_t d = key - 60;
    if (kf_index >= 15) {
        /* s1 / s2: ratio 1 plus +0.9 / +5 cents per octave of stretch */
        int32_t extra_mcent = kf_index == 15 ? 900 : 5000;
        int64_t semis_q24 = (int64_t)d * LA_SEMITONE_Q24;
        int64_t stretch = ((int64_t)d * extra_mcent * LA_OCTAVE_Q24) / (12LL * 1200000);
        return (la_log_t)(semis_q24 + stretch);
    }
    return (la_log_t)(((int64_t)la_keyfollow_q24[kf_index] * d * LA_SEMITONE_Q24) >> 24);
}

static void compile_pitch(const uint8_t *r, const la_note_ctx_t *ctx, la_partial_c *o)
{
    int32_t key = ctx->note;
    int32_t coarse = (int32_t)clamp_u(r[LA_TP_PITCH_COARSE], 96) - 36;
    int32_t fine   = (int32_t)clamp_u(r[LA_TP_PITCH_FINE], 100) - 50;
    uint8_t kf     = (uint8_t)clamp_u(r[LA_TP_PITCH_KF], 16);
    if (ctx->gm_velocity && kf >= 15) kf = 11;                              /* GM/GS: equal temperament, no MT-32 s1/s2 stretch */
    o->pitch = -(LA_OCTAVE_Q24 / 4) * 3                                     /* C4 relative to A4 */
             + key_pitch(kf, key)
             + (la_log_t)(((int64_t)coarse + ctx->key_shift) * LA_SEMITONE_Q24)
             + (la_log_t)(((int64_t)fine * LA_OCTAVE_Q24) / 1200);
    o->bender = r[LA_TP_BENDER] & 1;

    /* Pitch envelope: offset = (L - 50) x 2^(depth - 10) semitones x velocity multiplier
     * 1 - (127 - vel) x 2^(sens - 10) (sens 0..3). */
    int32_t depth = (int32_t)clamp_u(r[LA_TP_PENV_DEPTH], 10);
    int32_t vs    = (int32_t)clamp_u(r[LA_TP_PENV_VELO], 3);
    int64_t vmul_q16 = 65536;
    if (vs > 0) vmul_q16 = 65536 - (((int64_t)(127 - ctx->velocity) * 65536) >> (10 - vs));
    if (vmul_q16 < 0) vmul_q16 = 0;
    la_log_t lv[5];
    for (int i = 0; i < 5; i++) {
        int32_t l = (int32_t)clamp_u(r[LA_TP_PENV_L0 + i], 100) - 50;
        int64_t semis_q24 = ((int64_t)l * LA_SEMITONE_Q24) / (1 << (10 - depth));   /* depth 0 = 2^-10 per step */
        lv[i] = (la_log_t)((semis_q24 * vmul_q16) >> 16);
    }
    int32_t tk = tkf_steps_q8((uint8_t)clamp_u(r[LA_TP_PENV_TKF], 4), key);
    o->penv.start = lv[0];
    o->penv.n = 3;
    for (int i = 0; i < 3; i++) {
        int32_t t = (int32_t)clamp_u(r[LA_TP_PENV_T1 + i], 100);
        o->penv.target[i] = lv[i + 1];
        o->penv.time[i] = ticks16(t ? law_ticks(la32_pitch_time_us, t * 256 - tk) : 0);
    }
    {
        int32_t t = (int32_t)clamp_u(r[LA_TP_PENV_T1 + 3], 100);
        o->penv.rel_target = lv[4];
        o->penv.rel_time = ticks16(t ? law_ticks(la32_pitch_time_us, t * 256 - tk) : 0);
    }

    /* LFO: triangle, half-period = pitch time law at (101 - rate);
     * peak depth 2 x depth / 4096 octave, plus wheel x sens / 128 at run time. */
    int32_t rate = (int32_t)clamp_u(r[LA_TP_LFO_RATE], 100);
    uint32_t half_ms = law_ticks(la32_pitch_time_us, (101 - rate) * 256);
    if (half_ms < 1) half_ms = 1;
    o->lfo_inc   = 0x80000000u / half_ms;
    o->lfo_depth = (la_log_t)clamp_u(r[LA_TP_LFO_DEPTH], 100) * 8192;
    o->lfo_sens  = (int32_t)clamp_u(r[LA_TP_LFO_MOD], 100);
}

/* --- TVF (synth partials) ------------------------------------------------ */

static void compile_tvf(const uint8_t *r, const la_note_ctx_t *ctx, la_partial_c *o, la_log_t osc_log2hz)
{
    int32_t key = ctx->note;
    uint8_t pkf = (uint8_t)clamp_u(r[LA_TP_PITCH_KF], 16);
    int64_t r_pitch_q16 = pkf >= 15 ? 65536 : ((int64_t)la_keyfollow_q24[pkf] >> 8);
    int64_t r_tvf_q16 = la32_tvf_kf_q16[clamp_u(r[LA_TP_TVF_KF], 14)];
    /* keyfollow term: (r_TVF - r_pitch) x (key - 60) x 21/16 units */
    int64_t kft = ((r_tvf_q16 - r_pitch_q16) * (key - 60) * 21) / 16;
    /* bias term: keys past the point x m / 16 units */
    int64_t bias = ((int64_t)bias_keys(r[LA_TP_TVF_BIAS_PT], key) * la32_tvf_bias_m[clamp_u(r[LA_TP_TVF_BIAS_LVL], 14)] * LA_UNIT) / 16;
    int64_t c = (int64_t)clamp_u(r[LA_TP_TVF_CUTOFF], 100) * LA_UNIT + (LA_UNIT * 157 / 2) + kft + bias;

    /* positive results limited so the absolute base cutoff stays below about 8.2 kHz */
    int64_t cap = 128LL * LA_UNIT + (((int64_t)(LOG2_8200_Q24 - osc_log2hz) * 16 * LA_UNIT) >> 24);
    if (c > 128LL * LA_UNIT && c > cap) c = cap > 128LL * LA_UNIT ? cap : 128LL * LA_UNIT;
    /* 1st-gen quirk: results at or below -64 units (relative to 128.5) snap to 103 */
    if (c <= 64LL * LA_UNIT + LA_UNIT / 2) c = 103LL * LA_UNIT;
    c = (c / LA_UNIT) * LA_UNIT;                                            /* integer units, as documented */
    o->c_base = (int32_t)c;
    o->c_max  = 240 * LA_UNIT;
    o->cutoff = osc_log2hz + (la_log_t)(((c - 128LL * LA_UNIT) * (1LL << 20)) / LA_UNIT);

    /* D = clamp((vel x EV / 64 + 109 - EV + (key - 60) / 2^(4 - DKF)) x DEPTH / 64, 0, 255) */
    int32_t ev  = (int32_t)clamp_u(r[LA_TP_TVF_ENV_VELO], 100);
    int32_t dkf = (int32_t)clamp_u(r[LA_TP_TVF_ENV_DKF], 4);
    int32_t dep = (int32_t)clamp_u(r[LA_TP_TVF_ENV_DEPTH], 100);
    int32_t inner = (ctx->velocity * ev) / 64 + 109 - ev + (key - 60) / (1 << (4 - dkf));
    int32_t D = la_clamp_i32((inner * dep) / 64, 0, 255);

    int32_t tk = tkf_steps_q8((uint8_t)clamp_u(r[LA_TP_TVF_ENV_TKF], 4), key);
    o->fenv.start = 0;
    o->fenv.n = 4;
    int32_t prev_off = 0;
    for (int i = 0; i < 4; i++) {
        int32_t l = (int32_t)clamp_u(r[LA_TP_TVF_L1 + i], 100);
        int32_t t = (int32_t)clamp_u(r[LA_TP_TVF_T1 + i], 100);
        int32_t off = (D * l) / 256;
        o->fenv.target[i] = off * LA_UNIT;
        o->fenv.time[i] = t ? seg_ticks(t * 256 - (i ? tk : 0), off - prev_off) : 0;
        prev_off = off;
    }
    o->fenv.rel_target = 0;
    o->fenv.rel_slope = release_slope_per_tick((uint8_t)clamp_u(r[LA_TP_TVF_T1 + 4], 100));
}

/* --- TVA ------------------------------------------------------------------ */

/* Attenuations of A_base that are fixed at note-on: TVA level, velocity, bias. */
int32_t la_tva_static_att(const uint8_t *r, const la_note_ctx_t *ctx)
{
    int32_t key = ctx->note;
    /* integer attenuation components, each truncated (matches the documented values) */
    int32_t a = la32_level_att[clamp_u(r[LA_TP_TVA_LEVEL], 100)];
    int32_t s = (int32_t)clamp_u(r[LA_TP_TVA_VELO], 100) - 50;             /* |S-50| - (S-50)(vel-64)/64 */
    if (ctx->gm_velocity && !ctx->gm_banks && r[LA_TP_TVA_VELO] > 100)      /* GM hybrid: 101..127 = x1..x2 the */
        s = 50 + (int32_t)((clamp_u(r[LA_TP_TVA_VELO], 127) - 100) * 50 / 27); /* SC-55 law (steeper tones) */
    if (ctx->gm_banks || ctx->gm_velocity) {
        /* GM/GS: square-law velocity (40 log10(vel/127) dB at full sensitivity), measured on the SC-55 */
        int32_t v = ctx->velocity ? ctx->velocity : 1;
        a += (s * (int32_t)la32_gm_vel_att[v]) / 50;
    } else {
        a += (s < 0 ? -s : s) - (s * (ctx->velocity - 64)) / 64;
    }
    for (int b = 0; b < 2; b++) {                                           /* keys past x coef / 32 */
        int32_t k = bias_keys(r[LA_TP_TVA_BIAS_PT1 + 2 * b], key);
        a += (k * la32_tva_bias_coef[clamp_u(r[LA_TP_TVA_BIAS_LVL1 + 2 * b], 12)]) / 32;
    }
    return a;
}

/* A_base = clamp(155 - volume terms - fixed attenuations, 0, 155) - res/2 (Q16 units) */
int32_t la_tva_base_from(int32_t static_att, int32_t vol_att, uint8_t res)
{
    int32_t a = la_clamp_i32(155 - vol_att - static_att, 0, 155);
    return (a - (int32_t)(res / 2)) * LA_UNIT;
}

int32_t la_tva_base_units(const uint8_t *r, const la_note_ctx_t *ctx)
{
    return la_tva_base_from(la_tva_static_att(r, ctx), ctx->skip_vol ? 0 : ctx->vol_att,
                            (uint8_t)clamp_u(r[LA_TP_TVF_RES], 30));
}

static void compile_tva(const uint8_t *r, const la_note_ctx_t *ctx, la_partial_c *o)
{
    int32_t key = ctx->note;
    int32_t base = la_tva_base_units(r, ctx);
    o->tva_static = la_tva_static_att(r, ctx);
    o->skip_vol = ctx->skip_vol;
    o->vol0 = ctx->skip_vol ? 0 : ctx->vol_att;
    int32_t lv[4];
    for (int i = 0; i < 4; i++) lv[i] = base + (int32_t)clamp_u(r[LA_TP_TVA_L1 + i], 100) * LA_UNIT;

    int32_t t1 = (int32_t)clamp_u(r[LA_TP_TVA_T1], 100);
    int32_t tv = (int32_t)clamp_u(r[LA_TP_TVA_VF], 4);
    int32_t t1q = t1 * 256;
    if (ctx->velocity > 64) {                                               /* shortened only, whole steps */
        t1q -= ((ctx->velocity - 64) / (1 << (6 - tv))) * 256;
        if (t1q < 256) t1q = 256;                                           /* stays at least 1 */
    }
    int32_t tk = tkf_steps_q8((uint8_t)clamp_u(r[LA_TP_TVA_TKF], 4), key);

    o->aenv.n = 4;
    if (r[LA_TP_TVA_L1 + 3] == 0) {                                          /* sustain level 0: T4 ramps to silence and ends */
        lv[3] = 0;
        o->aenv.end_at_sustain = 1;
    }
    if (t1 == 0) {
        o->aenv.start = lv[0];
        o->aenv.time[0] = 0;
    } else {
        o->aenv.start = base;                                               /* jump to A_base, ramp to A_base + L1 */
        o->aenv.time[0] = seg_ticks(t1q, (lv[0] - base) / LA_UNIT);
    }
    o->aenv.target[0] = lv[0];
    for (int i = 1; i < 4; i++) {
        int32_t t = (int32_t)clamp_u(r[LA_TP_TVA_T1 + i], 100);
        o->aenv.time[i] = t ? seg_ticks(t * 256 - tk, (lv[i] - lv[i - 1]) / LA_UNIT) : 0;
        o->aenv.target[i] = lv[i];
    }
    o->aenv.rel_target = 0;
    o->aenv.rel_slope = release_slope_per_tick((uint8_t)clamp_u(r[LA_TP_TVA_T1 + 4], 100));
    o->gain = (la_log_t)((int64_t)(lv[0] - 255 * LA_UNIT) * 16);            /* Q16 units -> Q8.24 octaves */
}

static void partial_compile(const uint8_t *r, uint8_t type, const la_note_ctx_t *ctx, la_partial_c *o);

static uint16_t scale_ticks(uint16_t t, uint32_t q8)
{
    uint32_t v = ((uint32_t)t * (q8 & 0xFFFFu) + 128u) >> 8;
    return (uint16_t)(v < 1 ? 1 : v > 65535 ? 65535 : v);
}

static uint16_t edit_ticks(uint16_t t, uint32_t q8, uint32_t add)
{
    uint32_t v = scale_ticks(t ? t : 1, q8) + add;
    return (uint16_t)(v > 65535 ? 65535 : v);
}

static void env_edit(la_envp_t *e, const la_hyb_edit_t *x)
{
    /* as the SC-55 (reference side): attack moves the first two segments, decay the last two */
    e->time[0] = edit_ticks(e->time[0], x->att_q8, x->att_add);
    e->time[1] = edit_ticks(e->time[1], x->att_q8, 0);
    for (int i = 2; i < LA_ENV_MAX_SEG; i++) e->time[i] = edit_ticks(e->time[i], x->dec_q8, x->dec_add);
    if (e->rel_time) e->rel_time = edit_ticks(e->rel_time, x->rel_q8, x->rel_add);
    if (e->rel_slope > 0) {                                 /* a slope: slower by the ratio of the new time */
        uint32_t q = x->rel_q8 + (x->rel_add ? (x->rel_add * 256u) / 100u : 0u);   /* (an added time against ~100 ms) */
        if (!q) q = 1;
        uint32_t s = (uint32_t)e->rel_slope;
        e->rel_slope = (la_log_t)((s / q) * 256u + ((s % q) * 256u) / q);
    }
}

void la_partial_compile(const uint8_t *r, uint8_t type, const la_note_ctx_t *ctx, la_partial_c *o)
{
    uint8_t edited[LA_PARTIAL_RAW];
    if (ctx->edit && ctx->edit->cut_steps < 0) {
        memcpy(edited, r, LA_PARTIAL_RAW);
        int32_t c = (int32_t)clamp_u(edited[LA_TP_TVF_CUTOFF], 100) + ctx->edit->cut_steps;
        edited[LA_TP_TVF_CUTOFF] = (uint8_t)(c < 0 ? 0 : c);
        r = edited;
    }
    partial_compile(r, type, ctx, o);
    if (ctx->edit) {
        const la_hyb_edit_t *e = ctx->edit;
        /* an instant attack lengthened: start at the envelope's base (silence) */
        if (e->att_add && o->aenv.start == o->aenv.target[0])
            o->aenv.start = o->aenv.target[0] - (la_log_t)clamp_u(r[LA_TP_TVA_L1], 100) * LA_UNIT;
        env_edit(&o->aenv, e);
        env_edit(&o->fenv, e);
        o->lfo_depth += e->vdepth_add;
        if (o->lfo_depth < 0) o->lfo_depth = 0;
        o->lfo_inc = (uint32_t)(((uint64_t)o->lfo_inc * e->vrate_q8) >> 8);
    }
}

static void partial_compile(const uint8_t *r, uint8_t type, const la_note_ctx_t *ctx, la_partial_c *o)
{
    memset(o, 0, sizeof *o);
    o->type = type;
    o->no_sustain = ctx->env_mode & 1;
    o->hires = ctx->gm_banks || ctx->hires;
    o->noise = (type == LA_PT_SYNTH) && ctx->gm_velocity && !ctx->gm_banks && (r[LA_TP_WAVEFORM] & 4)
             ? (uint8_t)((r[LA_TP_WAVEFORM] & 16) ? (2u + (r[LA_TP_WAVEFORM] & 3u)) : 1u)
             : 0u;
    o->saw = (type == LA_PT_SYNTH) && !o->noise && (r[LA_TP_WAVEFORM] & 1);
    if (o->noise) o->nz_damp_q14 = (int16_t)(32767 - (int32_t)clamp_u(r[LA_TP_TVF_RES], 30) * 31129 / 30);
    o->nz_blue = (uint8_t)(o->noise == 1 && (r[LA_TP_WAVEFORM] & 8));            /* (bit 3: no formants either) */

    /* PW' = PW x 2.55 + (velocity - 64) x (sens - 7), clamped 0..255 */
    /* GM hybrid: PW velocity bits 5 / 6 loop the pitch / TVA envelope (reaching sustain restarts it while
     * the key is down: Bird Tweet's chirps, Telephone's clapper; the MT-32's range 0..14 leaves them clear) */
    int hyb = ctx->gm_velocity && !ctx->gm_banks;
    uint8_t pwv = hyb ? (uint8_t)(r[LA_TP_PW_VELO] & 31) : r[LA_TP_PW_VELO];
    int32_t pw = ((int32_t)clamp_u(r[LA_TP_PW], 100) * 255) / 100
               + (ctx->velocity - 64) * ((int32_t)clamp_u(pwv, 14) - 7);
    o->pw = (uint8_t)la_clamp_i32(pw, 0, 255);

    compile_pitch(r, ctx, o);
    la_log_t osc_log2hz = o->pitch + LOG2_440_Q24 - (o->saw ? LA_OCTAVE_Q24 : 0);
    compile_tvf(r, ctx, o, osc_log2hz);
    compile_tva(r, ctx, o);
    o->penv.loop = (uint8_t)(hyb && (r[LA_TP_PW_VELO] & 32));
    o->aenv.loop = (uint8_t)(hyb && (r[LA_TP_PW_VELO] & 64));

    /* Resonance sine level against the plateau: 6.0 - 1.5 (31 - res) dB */
    o->res = (uint8_t)clamp_u(r[LA_TP_TVF_RES], 30);
    {
        int64_t db_x100 = 600 - 150 * (31 - (int64_t)o->res);
        la_log_t oct = (la_log_t)((db_x100 * 100 * (1 << 24)) / 60206);   /* dB x100 -> octaves (6.0206 dB each) */
        o->res_amp_q15 = (int32_t)(la_gain_q30(oct) >> 15);
    }
    o->res_k = res_decay_k[o->res >> 2];

    if (type == LA_PT_PCM) {
        uint32_t wave = r[LA_TP_PCM_WAVE] & 0x7F;
        if (ctx->gm_banks) wave |= (uint32_t)((r[LA_TP_WAVEFORM] >> 1) & 3u) << 7;   /* GM sample banks */
        if (ctx->bank && wave < ctx->bank->n_waves) o->wave = &ctx->bank->waves[wave];
        else o->type = LA_PT_OFF;
        if (!ctx->gm_banks) o->ref_pitch = la_mt32_wave_pitch[wave & 0x7F];
        o->pcm_filter = (uint8_t)((ctx->gm_banks || ctx->pcm_tvf) && r[LA_TP_TVF_CUTOFF] < 100);
    }
    /* waveform bit 3 (GM hybrid): this partial bypasses the formants (a formant voice's
     * fundamental, 1.0 against the formants' strengths) */
    if (type == LA_PT_SYNTH && ctx->vowel && ctx->vowel < LA_GM_VOWELS && !(r[LA_TP_WAVEFORM] & 8)) {   /* only set in GM mode */
        o->vowel = ctx->vowel;
        /* bandwidth at least 3/4 of the note's frequency: at high notes the
         * harmonics fall between narrow formants (sung vowels widen there) */
        la_log_t l2 = o->pitch + LOG2_440_Q24;                                   /* log2 Hz, Q24 */
        int32_t e = (int32_t)(l2 >> 24);
        uint32_t hz = e < 0 ? 0u : e > 14 ? 16384u
                    : (uint32_t)(((1u << e) * (16777216ull + (uint64_t)(l2 & 0xFFFFFF))) >> 24);
        uint32_t bw_min = hz * 3 / 4;
        for (int k = 0; k < 3; k++) {
            uint16_t bw = vowel_tab[o->vowel][k][1], fc = vowel_tab[o->vowel][k][0];
            if (bw & LA_FM_EXACT) bw &= (uint16_t)~LA_FM_EXACT;                  /* as given (a formant voice's spec) */
            else if (bw < bw_min) bw = (uint16_t)(bw_min > 4000 ? 4000 : bw_min);
            /* "oo" below its F1: F1 on the fundamental (formant tuning). At 330 Hz
             * it picked the 2nd-4th harmonic of low notes over a weak fundamental
             * (E2: harmonics 1-5 within 10 dB, "low end distortion"); the SC-55's
             * Voice Oohs is fundamental-led on every note; the gain falls 2.4
             * dB/octave below F1 as the SC-55 stays level across the range */
            int32_t gain = vowel_tab[o->vowel][k][2];
            uint8_t mode = vowel_mode[o->vowel];
            int series = mode == 2 || (mode == 3 && k < 2);              /* a series stage's gain is the output's */
            /* a voice's formant fades as the fundamental rises through it (a soprano above
             * F1 loses the vowel): full below 0.8 fc, gone above 1.25 fc, linear in log
             * frequency between; the instrument banks (5-8) keep theirs */
            if (LA_VOWEL_SUNG(o->vowel) && !series) {
                la_log_t d = l2 - (la_log2_q30((uint32_t)fc << 16) + (14 << 24));   /* log2(f0 / fc), Q24 */
                const la_log_t h = 5401371;                                           /* log2(1.25), Q24 */
                if (d >= h) gain = 0;
                else if (d > -h) gain = (int32_t)(((int64_t)gain * (h - d)) / (2 * h));
            }
            if (o->vowel == 2 && k == 0 && hz < fc) {
                la_log_t d = l2 - (la_log2_q30((uint32_t)fc << 16) + (14 << 24));  /* octaves under F1, Q24 (< 0) */
                gain = (int32_t)(((int64_t)gain * la_exp2_u32((16 << 24) + d * 2 / 5)) >> 16);
                fc = (uint16_t)(hz < 40 ? 40 : hz);
            }
            formant_coeffs(fc, bw, &o->fm_a1[k], &o->fm_a2[k], &o->fm_g[k]);
            o->fm_mode = mode == 1 ? 0 : mode;
            o->fm_tilt_k = vowel_tilt_k[o->vowel];
            o->fm_breath = vowel_breath[o->vowel];
            if (mode == 1 && k == 1) gain = -gain;
            if (series)                                                  /* a series stage: 1 + a1 + a2, unity at DC */
                o->fm_g[k] = (int16_t)(16384 + o->fm_a1[k] + o->fm_a2[k]);
            o->fm_gain[k] = (int16_t)gain;
        }
    }
}

void la_string_compile(const uint8_t *r, const la_note_ctx_t *ctx, la_partial_c *o)
{
    o->type = LA_PT_STRING;
    o->saw = 0;
    o->vowel = 0;
    int32_t key = ctx->note;
    /* T60 at C4: 8 s x 2^((cutoff - 60) / 10); per octave above C4 x 2^(-ratio) */
    la_log_t t60 = (3 << 24) + (la_log_t)((((int64_t)clamp_u(r[LA_TP_TVF_CUTOFF], 100) - 60) << 24) / 10);
    int64_t kf = la32_tvf_kf_q16[clamp_u(r[LA_TP_TVF_KF], 14)];
    t60 -= (la_log_t)((kf * (key - 60) << 24) / (12 * 65536));
    o->str_t60 = t60;
    /* hold (TVF L1, x 10 ms; 0 off) and its T60 (TVF L2, the cutoff byte's law; 0: the same T60) */
    o->str_hold_n = (uint32_t)clamp_u(r[LA_TP_TVF_L1], 100) * 320;
    o->str_t60_hold = t60;
    if (r[LA_TP_TVF_L1 + 1])
        o->str_t60_hold = (3 << 24) + (la_log_t)((((int64_t)clamp_u(r[LA_TP_TVF_L1 + 1], 100) - 60) << 24) / 10)
                        - (la_log_t)((kf * (key - 60) << 24) / (12 * 65536));
    o->str_damp_q15 = (int32_t)clamp_u(r[LA_TP_TVF_RES], 30) * 32768 / 60;
    /* stiffness (TVF L3): partials sharp of n f0 as a piano string's (B at C4 2.5e-5 x 2^((code - 1) / 2)) */
    o->str_stiff = (uint8_t)clamp_u(r[LA_TP_TVF_L1 + 2], 15);
    /* static high-pass at the output (TVF L4: corner 10 Hz x code, 0 off; a shamisen's or koto's thin
     * fundamental, the same corner on every key): two one-poles, a = 1 / (1 + 2 pi fc / fs) */
    o->str_hp_a = 0;
    if (r[LA_TP_TVF_L1 + 3]) {
        int64_t wq = (int64_t)clamp_u(r[LA_TP_TVF_L1 + 3], 100) * 10 * 6434 / 1000;   /* 2 pi fc / 32000, Q15 */
        o->str_hp_a = (int32_t)((32768LL * 32768) / (32768 + wq));
    }
    o->str_hp_n = r[LA_TP_TVF_T1 + 3] ? 4 : 2;                                  /* TVF T4: 24 dB/oct (Shamisen) */
    /* hammer contact, us: 500 + 40 x (100 - depth) at C4, x 2^(-(key - 60) / (12 + 6 DKF)), longer when soft */
    int64_t us = 500 + 40 * (100 - (int64_t)clamp_u(r[LA_TP_TVF_ENV_DEPTH], 100));
    int32_t halve = 12 + 6 * (int32_t)clamp_u(r[LA_TP_TVF_ENV_DKF], 4);        /* keys per halving: 12 .. 36 */
    us = (us * la_exp2_u32((16 << 24) - (la_log_t)(((int32_t)(key - 60) << 24) / halve))) >> 16;
    int32_t vs = (int32_t)clamp_u(r[LA_TP_TVF_ENV_VELO], 100);
    int64_t sv = 127 - (int64_t)ctx->velocity;
    us += (us * vs * 4 * sv * sv) / (100LL * 127 * 127);                      /* square law: up to x5 at velocity 0 */
    if (us > 6000) us = 6000;
    int32_t w = (int32_t)((us * 32) / 1000);
    o->str_hammer_w = w < 2 ? 2 : w;
    o->str_pos_q15 = (int32_t)clamp_u(r[LA_TP_PW], 100) * 128;
    /* click: a 4-sample half-sine at the strike (2-6 kHz), x velocity^2; the PCM wave byte, 0..100 */
    int64_t v = ctx->velocity;
    o->str_click_q15 = (int32_t)(((int64_t)clamp_u(r[LA_TP_PCM_WAVE], 100) * 983 * v * v) / (127 * 127));   /* up to 3 x the pulse */
    /* pick noise (a plectrum drags; the SC-55's driven guitar attack is noisy, not a clean pulse train) */
    o->str_noise_q15 = (int32_t)(((int64_t)clamp_u(r[LA_TP_TVF_T1], 100) * 327 * v) / 127);
    o->str_noise_n = (uint32_t)clamp_u(r[LA_TP_TVF_T1 + 1], 100) * 32;
    /* its low-pass (TVF T3; 0 off): two one-poles at 1024 x 2^(T3 / 20) Hz, k = w / (1 + w) */
    o->str_noise_k = 32768;
    if (r[LA_TP_TVF_T1 + 2]) {
        uint32_t fc = la_exp2_u32((10 << 24) + (la_log_t)(((int64_t)clamp_u(r[LA_TP_TVF_T1 + 2], 100) << 24) / 20));
        uint32_t wq = (uint32_t)(((uint64_t)fc * 6434u) / 1000u);              /* 2 pi fc / 32000, Q15 */
        o->str_noise_k = (int32_t)(((uint64_t)wq << 15) / (32768u + wq));
    }
    /* piano (TVF T5, 0 off; ADR-0008 round 9): bits 0-3 the damper, a released string's T60 of
     * 10 ms x 2^((code + 1) / 2) at C4 (the string's key follow: bass dampers are slower), the loop
     * damping at its most; bits 4-6 the soundboard knock, the noise low-pass falling that many
     * octaves over the noise (commuted synthesis: the knock's spectrum contracts as the board rings) */
    uint8_t pb = r[LA_TP_TVF_T1 + 4];
    o->str_t60_damper = 0;
    if (pb & 15)
        o->str_t60_damper = -111465970 + ((la_log_t)((pb & 15) + 1) << 23)    /* log2(0.01) = -6.6439, Q24 */
                          - (la_log_t)((kf * (key - 60) << 24) / (12 * 65536));
    /* bit 7: the excitation band (the body's response folded into the strike, as commuted synthesis
     * does): centre 125 Hz x 2^(TVF bias point / 20), gain (TVF envelope time keyfollow - 50) / 2 dB,
     * Q 0.7; bytes the drive reads only on overdriven records */
    o->str_eq_f = 0;
    if (pb & 128) {
        uint32_t fc = la_exp2_u32((7 << 24) - 1052396 /* log2(125/128) */ + (la_log_t)(((int64_t)clamp_u(r[LA_TP_TVF_BIAS_PT], 100) << 24) / 20));
        if (fc > 3000) fc = 3000;                                              /* the SVF stays stable at Q 0.7 */
        o->str_eq_f = (int32_t)(2 * la_sine_read((uint32_t)(((uint64_t)fc << 32) / 64000)));   /* 2 sin(pi fc / fs) */
        o->str_eq_q = 23170;                                                  /* 1 / 0.7, Q14 */
        int32_t db2 = (int32_t)clamp_u(r[LA_TP_TVF_ENV_TKF], 100) - 50;         /* half dB */
        uint32_t A = la_exp2_u32((16 << 24) + (la_log_t)(((int64_t)db2 << 24) * 1000 / 2 / 6021));   /* 10^(dB / 20), Q16 */
        o->str_eq_k = (int32_t)(((int64_t)A - 65536) >> 4);                  /* A - 1, Q12 */
    }
    o->str_noise_kd = 0;
    if ((pb >> 4) & 7 && o->str_noise_n)
        o->str_noise_kd = la_gain_q30(-(la_log_t)((((pb >> 4) & 7) << 24) / o->str_noise_n));
}

void la_timbre_default(uint8_t *raw, const char *name, int square)
{
    memset(raw, 0, LA_TIMBRE_RAW);
    int end = 0;
    for (int i = 0; i < 10; i++) {
        if (!end && (!name || !name[i])) end = 1;
        raw[i] = (uint8_t)(end ? ' ' : name[i]);
    }
    raw[LA_TC_MUTE] = 0x1;
    for (int p = 0; p < 4; p++) {
        uint8_t *r = raw + LA_TIMBRE_COMMON + p * LA_PARTIAL_RAW;
        r[LA_TP_PITCH_COARSE] = 36;
        r[LA_TP_PITCH_FINE]   = 50;
        r[LA_TP_PITCH_KF]     = 11;
        r[LA_TP_BENDER]       = 1;
        r[LA_TP_WAVEFORM]     = square ? 0 : 1;
        r[LA_TP_PW_VELO]      = 7;
        for (int i = 0; i < 5; i++) r[LA_TP_PENV_L0 + i] = 50;
        r[LA_TP_LFO_RATE]     = 50;
        r[LA_TP_LFO_MOD]      = 50;
        r[LA_TP_TVF_CUTOFF]   = 80;
        r[LA_TP_TVF_KF]       = 11;
        r[LA_TP_TVF_BIAS_PT]  = 64;
        r[LA_TP_TVF_BIAS_LVL] = 7;
        r[LA_TP_TVF_ENV_DEPTH]= 30;
        r[LA_TP_TVF_ENV_VELO] = 30;
        r[LA_TP_TVF_T1 + 1]   = 40;
        r[LA_TP_TVF_T1 + 2]   = 50;
        r[LA_TP_TVF_T1 + 3]   = 50;
        r[LA_TP_TVF_T1 + 4]   = 50;
        r[LA_TP_TVF_L1 + 0]   = 100;
        r[LA_TP_TVF_L1 + 1]   = 70;
        r[LA_TP_TVF_L1 + 2]   = 40;
        r[LA_TP_TVF_L1 + 3]   = 30;
        r[LA_TP_TVA_LEVEL]    = 100;
        r[LA_TP_TVA_VELO]     = 50;
        r[LA_TP_TVA_BIAS_PT1] = 64;
        r[LA_TP_TVA_BIAS_LVL1]= 12;
        r[LA_TP_TVA_BIAS_PT2] = 0;
        r[LA_TP_TVA_BIAS_LVL2]= 12;
        r[LA_TP_TVA_T1 + 1]   = 40;
        r[LA_TP_TVA_T1 + 2]   = 50;
        r[LA_TP_TVA_T1 + 3]   = 50;
        r[LA_TP_TVA_T1 + 4]   = 40;
        r[LA_TP_TVA_L1 + 0]   = 100;
        r[LA_TP_TVA_L1 + 1]   = 95;
        r[LA_TP_TVA_L1 + 2]   = 90;
        r[LA_TP_TVA_L1 + 3]   = 90;
    }
}
