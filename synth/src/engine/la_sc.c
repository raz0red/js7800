#include <string.h>
#include "la_sc.h"

/* GS tone edits: parameter steps per edit step (measured against the reference, tools/gs_nrpn_probe.py) */
#ifndef SC_EDIT_CUTOFF
#define SC_EDIT_CUTOFF 1
#endif
#ifndef SC_EDIT_VDEPTH
#define SC_EDIT_VDEPTH 2                   /* measured: depth table steps per edit step */
#endif
#ifndef SC_EDIT_TIME
#define SC_EDIT_TIME 2                     /* measured: envelope time table steps per edit step */
#endif
#include "la_partial.h"
#include "la_osc.h"
#include "la_tables.h"

#define TICK_MS 1                      /* control tick = LA_BLOCK samples = 1 ms */
#define Q24 16777216

/* ---- tables and helpers ---------------------------------------------------- */

static uint32_t sc_rand(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return *s; }

static uint32_t isqrt_u32(uint32_t v)
{
    uint32_t r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1;
        b >>= 2;
    }
    return r;
}

static uint16_t env_ticks(uint8_t t)
{
    uint16_t ms = sc_env_time_ms[t & 127];
    return ms ? ms : 0;
}

/* Linear segments are linear in amplitude; exponential ones approach the
 * target with tau = 0.089 T and snap to it at T (measured). mul: Q16 time
 * multiplier (time keyfollow and velocity). */
static void env_seg(la_sc_env_t *e, int32_t target, uint8_t t, uint32_t mul)
{
    uint32_t n32 = la_umul_sr(env_ticks(t), mul, 16);
    uint16_t n = (uint16_t)(n32 > 65000u ? 65000u : n32);
    if (env_ticks(t) && !n) n = 1;
    e->target = target;
    e->expo = !(t & 0x80);
    if (n == 0) { e->value = target; e->ticks = 0; return; }
    e->ticks = n;
    if (e->expo) {
        /* coef = exp(-1 / (0.089 n)) = 2^(-16.21 / n) */
        e->coef = (int32_t)(la_gain_q30(-(la_log_t)(271959622 / n)) >> 6);
    } else {
        int64_t diff = (int64_t)target - e->value;
        if (diff >= INT32_MIN && diff <= INT32_MAX) {
            e->step = (int32_t)diff / (int32_t)n;
        } else {
            int32_t h = (int32_t)(diff / 2);
            int32_t r = (int32_t)(diff - (int64_t)h * 2);
            e->step = (h / (int32_t)n) * 2 + (2 * (h % (int32_t)n) + r) / (int32_t)n;
        }
    }
}

static void env_tick(la_sc_env_t *e)
{
    if (!e->ticks) return;
    if (e->expo) e->value = e->target + (int32_t)(((int64_t)(e->value - e->target) * e->coef) >> 24);
    else e->value += e->step;
    if (--e->ticks == 0) e->value = e->target;
}

/* ---- LFO ----------------------------------------------------------------- */

static void lfo_init(la_sc_lfo_t *l, uint8_t wave, uint8_t rate, uint8_t delay, uint8_t fade, uint32_t seed)
{
    memset(l, 0, sizeof *l);
    l->wave = wave & 15;
    l->inc = (uint32_t)(((uint64_t)sc_lfo_rate_centihz[rate & 127] << 32) / (100u * 1000u));   /* per 1 ms tick */
    l->delay = (uint16_t)(delay ? sc_lfo_delay_ms[delay & 127] : 0);
    l->fade = (uint16_t)(fade ? sc_lfo_delay_ms[fade & 127] : 0);
    l->phase = (uint32_t)(wave >> 4) << 28;                   /* start phase offset (high nibble) */
    l->rnd = seed | 1u;
}

/* returns Q15 value scaled by the delay/fade window */
static int32_t lfo_tick(la_sc_lfo_t *l)
{
    l->t++;
    if (l->t <= l->delay) return 0;
    uint32_t prev = l->phase;
    l->phase += l->inc;
    int32_t v;
    switch (l->wave) {
    case 1:  v = (int32_t)l->phase < 0 ? -32767 : 32767; break;                          /* square */
    case 2:  v = (int32_t)(l->phase >> 16) - 32768; break;                               /* saw up */
    case 8:  if (l->phase < prev) l->hold = (int32_t)(sc_rand(&l->rnd) >> 17) - 16384;   /* S&H */
             v = l->hold * 2; break;
    case 9:  if (l->phase < prev) l->hold = (int32_t)(sc_rand(&l->rnd) >> 17) - 16384;   /* slow random */
             v = l->hold; break;
    case 3:  v = -(((int32_t)((l->phase * 3u) >> 16) - 32768) * 45) / 100; break;   /* descending ramp, 3x rate, 45 % (measured) */
    default: v = la_sine_read(l->phase); break;
    }
    uint32_t since = l->t - l->delay;
    if (l->fade && since < l->fade) v = (v * (int32_t)since) / (int32_t)l->fade;
    return v;
}

/* ---- pan ----------------------------------------------------------------- */

void la_sc_pan_gains(int32_t pan, int32_t *gl, int32_t *gr)
{
    int32_t x = pan + 64;
    if (x < 0) x = 0;
    if (x > 127) x = 127;
    *gl = sc_pan_l[x];
    *gr = sc_pan_r[x];
}

/* ---- bank map -------------------------------------------------------------- */

static uint16_t lookup(uint8_t bank, uint8_t prog)
{
    for (uint32_t i = 0; i < sc_bank_entry_count; i++)
        if (sc_bank_entries[i].bank == bank && sc_bank_entries[i].prog == prog) return sc_bank_entries[i].tone;
    return 0xFFFF;
}

uint16_t la_sc_tone_for(uint8_t bank, uint8_t program)
{
    if (bank >= 64 && bank <= 125) return 0xFFFF;
    uint16_t t = lookup(bank, program);
    if (t == 0xFFFF && bank < 64) t = lookup(bank & ~7u, program);
    if (t == 0xFFFF) t = lookup(0, program);
    return t;
}

/* TVF envelope shift: 0.756 x depth x (L - 64) / 63 cutoff index steps, Q24 (depth after velocity, x 256) */
static int32_t fenv_semis(const la_sc_t *s, uint8_t L)
{
    return (int32_t)(((int64_t)756 * s->fdepth * ((int32_t)L - 64) * Q24) / (1000 * 63 * 256));
}

/* pitch envelope: 18.9 cents x depth x (L - 64) / 63 (downward about twice), semitones Q24 */
static int32_t penv_semis(const la_sc_t *s, uint8_t L)
{
    int32_t l = (int32_t)L - 64;
    int64_t v = ((int64_t)189 * s->pdepth * l * Q24) / (63 * 1000 * 256);
    return (int32_t)(l < 0 ? 2 * v : v);
}

/* time key-follow: x 2^(0.038 (s - 64)(key - 60) / 12), Q16 */
static uint32_t tkf_mul(uint8_t sv, uint8_t key)
{
    int64_t oct_q24 = ((int64_t)38 * ((int32_t)sv - 64) * ((int32_t)key - 60) * Q24) / (1000 * 12);
    return la_exp2_u32((la_log_t)oct_q24 + (16 << 24));
}

uint32_t la_sc_time_kf_q16(uint8_t sv, uint8_t key) { return tkf_mul(sv, key); }

/* Approximate attack time (us) of a tone at a key (reference side): the SC-55's
 * key-dependent attack is mostly its samples' (each zone's unlooped attack,
 * shorter by the playback rate within the zone: time to -3 dB about 0.28 x
 * frames / 32 kHz x 2^(-(key - root)/12)), or its TVA T1 (with time keyfollow).
 * Returns the T1 part; the sample part in *smp_us */
static uint32_t attack_parts(const sc_tone_t *tone, uint8_t key, uint32_t *smp_us)
{
    const sc_partial_t *p = &tone->p[(tone->partials_used & 1) ? 0 : 1];
    uint32_t env = la_umul_sr((uint32_t)sc_env_time_ms[p->tva_T1 & 127] * 1000u, tkf_mul(p->tva_tkf14, key), 16);
    const sc_ms_t *ms = &sc_multisamples[p->ms];
    int k = key + (int)p->root_key_offset - 64;
    const sc_zone_t *z = &sc_zones[ms->first + ms->n - 1];
    for (uint32_t i = 0; i < ms->n; i++) {
        const sc_zone_t *c = &sc_zones[ms->first + i];
        if (k >= c->lo && k <= c->hi) { z = c; break; }
    }
    *smp_us = 0;
    if (z->atk) {
        uint32_t r = la_exp2_u32((la_log_t)(((int64_t)((int32_t)z->root - (int32_t)key) << 24) / 12) + (16 << 24));   /* Q16 */
        *smp_us = la_umul_sr((uint32_t)z->atk * 8750u, r, 16);         /* 0.28 / 32000 s = 8.75 us a frame */
    }
    return env;
}

/* the tone's attack is its samples' where its TVA attack is (nearly) instant
 * (Piccolo, flutes); otherwise its TVA T1's: a slow tone's unlooped sample part is
 * sustain, not attack (Bowed Glass: the sample model read it 4-11 dB quiet) */
uint32_t la_sc_attack_us(const sc_tone_t *tone, uint8_t key)
{
    uint32_t s60, sk;
    uint32_t e60 = attack_parts(tone, 60, &s60), ek = attack_parts(tone, key, &sk);
    return e60 < 30000u && s60 > e60 ? sk : ek;
}

/* time velocity: k = |s - 64| / 10, v' = (127 - vel) / 127; s < 64: x (1 - k v'), s > 64: / (1 - k v'), Q16 */
static uint32_t tvel_mul(uint8_t sv, uint8_t vel)
{
    int32_t k_v = (((int32_t)sv >= 64 ? (int32_t)sv - 64 : 64 - (int32_t)sv) * (127 - (int32_t)vel) * 65536) / (10 * 127);   /* k v' Q16 */
    int32_t f = 65536 - k_v;
    if (sv < 64) return (uint32_t)(f < 1024 ? 1024 : f);
    if (sv > 64) return f <= 0 ? 4096u : (uint32_t)(((uint64_t)1 << 32) / (uint32_t)f);   /* overflow: very short */
    return 65536u;
}

/* depth velocity: depth x (1 - k (127 - c) / 127), result x 256 */
static int32_t depth_vel(uint8_t depth, uint8_t sv, int32_t c)
{
    int32_t k_q8 = (((int32_t)sv - 64) * 256) / 10;
    int32_t f = 256 - (k_q8 * (127 - c)) / 127;
    if (f < 0) f = 0;
    return depth * f;
}

/* TVA bias (measured, sample residual removed): dB x 10 at C1..C8 for level offset 10 */
static const int16_t bias0_neg[8] = { 0, 0, 0, 0, -17, -37, -59, -82 };
static const int16_t bias0_pos[8] = { -69, -46, -22, 0, 7, 7, 7, 7 };
static const int16_t bias1_neg[8] = { 0, 0, 0, 0, 0, 0, -24, -46 };
static int32_t bias_db10(uint8_t point, uint8_t level, int key)
{
    const int16_t *row;
    int32_t l = (int32_t)level - 64;
    if (l == 0 || point > 1) return 0;
    if (point == 0) row = l < 0 ? bias0_neg : bias0_pos;
    else { if (l > 0) return 0; row = bias1_neg; }
    int32_t x = key - 24;                                       /* C1 = 24, one entry per octave */
    if (x < 0) x = 0;
    if (x > 84) x = 84;
    int32_t i = x / 12, f = x % 12;
    int32_t v = i < 7 ? row[i] + ((row[i + 1] - row[i]) * f) / 12 : row[7];
    return (v * (l < 0 ? -l : l)) / 10;
}

/* stretch tuning (pitch curve), cents at C1..C5 */
static int32_t stretch_cents(uint8_t curve, int key)
{
    static const int8_t c2[5] = { -12, -9, -4, 0, 2 }, c1[5] = { -18, -9, -4, 0, 2 };
    if (curve == 0 || curve > 2) return 0;
    const int8_t *c = curve == 1 ? c1 : c2;
    int32_t x = key - 24;
    if (x <= 0) return c[0];
    if (x >= 48) return c[4];
    int32_t i = x / 12, f = x % 12;
    return c[i] + ((c[i + 1] - c[i]) * f) / 12;
}

/* TVF LFO depth -> semitones (measured: table / 256), Q16 */
static int32_t tvf_lfo_semis_q16(uint8_t d)
{
    static const uint8_t x[9] = { 0, 8, 16, 32, 48, 64, 96, 112, 127 };
    static const int32_t y[9] = { 0, 17039, 32768, 65536, 98304, 131072, 190054, 294912, 1572864 };
    int i = 0;
    d &= 127;
    while (i < 7 && d > x[i + 1]) i++;
    return y[i] + (int32_t)(((int64_t)(y[i + 1] - y[i]) * (d - x[i])) / (x[i + 1] - x[i]));
}

/* TVF coefficient f x 16384 at a cutoff index (Q16), ROM table, linear between entries */
static int32_t cutoff_f(int32_t c)
{
    if (c <= 0) return sc_tvf_cutoff[0];
    if (c >= 128 << 16) return sc_tvf_cutoff[128];
    int32_t i = c >> 16, fr = c & 0xFFFF;
    return sc_tvf_cutoff[i] + ((((int32_t)sc_tvf_cutoff[i + 1] - (int32_t)sc_tvf_cutoff[i]) * fr) >> 16);
}

/* ---- note setup -------------------------------------------------------------- */

static const la_wave_t *zone_wave(const sc_partial_t *p, int key, const la_bank_t *bank, int32_t *att, uint8_t *root)
{
    const sc_ms_t *ms = &sc_multisamples[p->ms];
    int k = key + (int)p->root_key_offset - 64;
    if (k < 0) k = 0;
    if (k > 127) k = 127;
    for (uint32_t i = 0; i < ms->n; i++) {
        const sc_zone_t *z = &sc_zones[ms->first + i];
        if (k >= z->lo && k <= z->hi) { *att = z->att; *root = z->root; return z->slot < bank->n_waves ? &bank->waves[z->slot] : NULL; }
    }
    const sc_zone_t *z = &sc_zones[ms->first + ms->n - 1];
    *att = z->att;
    *root = z->root;
    return z->slot < bank->n_waves ? &bank->waves[z->slot] : NULL;
}

static int32_t tva_level(const la_sc_t *s, int i);

/* a 7-bit field (bit 7 kept: the segment shape or a flag) moved by d steps, clamped */
static uint8_t edit7(uint8_t v, int32_t d)
{
    int32_t x = (int32_t)(v & 127) + d;
    return (uint8_t)((v & 128) | (x < 0 ? 0 : x > 127 ? 127 : x));
}

int la_sc_start(la_sc_t *s, const sc_tone_t *tone, int pi, uint8_t key, uint8_t vel, const la_bank_t *bank,
                int drum, uint8_t drum_level, int8_t drum_pan, uint8_t drum_flags, const la_sc_edit_t *ed)
{
    la32_tables_init();
    memset(s, 0, sizeof *s);
    if (!bank || !(tone->partials_used & (1u << pi))) return 0;
    s->pc = tone->p[pi];
    uint8_t lrate = tone->lfo1_rate, ldelay = tone->lfo1_delay;
    if (ed) {
        sc_partial_t *e = &s->pc;
        /* measured: lowering the cutoff follows the index one step per step;
         * raising it changed nothing on the reference */
        e->tvf_cutoff = edit7(e->tvf_cutoff, ed->cutoff < 0 ? ed->cutoff * SC_EDIT_CUTOFF : 0);
        /* resonance (reference side): the damping value moves -2 per step (more
         * resonance), floor 8; the cutoff-dependent limit still applies */
        if (ed->resonance) {
            int32_t r = (int32_t)(e->tvf_resonance & 127) - 2 * ed->resonance;
            e->tvf_resonance = (uint8_t)((e->tvf_resonance & 128) | (r < 8 ? 8 : r > 127 ? 127 : r));
        }
        /* envelope times, TVA and TVF (reference side): attack T1-T2, decay T3-T4, release T5 */
        int32_t at = ed->attack * SC_EDIT_TIME, dc = ed->decay * SC_EDIT_TIME, rl = ed->release * SC_EDIT_TIME;
        e->tva_T1 = edit7(e->tva_T1, at);  e->tvf_T1 = edit7(e->tvf_T1, at);
        e->tva_T2 = edit7(e->tva_T2, at);  e->tvf_T2 = edit7(e->tvf_T2, at);
        e->tva_T3 = edit7(e->tva_T3, dc);  e->tvf_T3 = edit7(e->tvf_T3, dc);
        e->tva_T4 = edit7(e->tva_T4, dc);  e->tvf_T4 = edit7(e->tvf_T4, dc);
        e->tva_T5 = edit7(e->tva_T5, rl);  e->tvf_T5 = edit7(e->tvf_T5, rl);
        e->pitch_lfo1_depth = edit7(e->pitch_lfo1_depth, ed->vib_depth * SC_EDIT_VDEPTH);
        lrate = edit7(lrate, ed->vib_rate);
        ldelay = edit7(ldelay, 2 * ed->vib_delay);            /* (reference side: 2 delay steps) */
    }
    const sc_partial_t *p = &s->pc;
    s->tone = tone; s->p = &s->pc; s->key = key; s->vel = vel; s->drum = (uint8_t)drum;
    int32_t zatt = 0;
    s->wave = zone_wave(p, key, bank, &zatt, &s->zroot);
    if (!s->wave || !s->wave->length) return 0;
    s->wave_att = (int32_t)(-(s->wave->gain >> 12)) + zatt;          /* octaves Q24 -> log units, + zone correction */
    s->note_off_ok = drum ? (drum_flags & 1u) : 1;
    /* pitch in semitones (MIDI scale): key follow around C4, coarse, fine (about 1 cent / step) */
    int32_t kf = ((int32_t)p->pitch_keyfollow - 64) * 10;              /* percent */
    int32_t semis_q16 = (60 << 16) + (int32_t)(((int64_t)((int32_t)key - 60) * kf * 65536) / 100)
                      + ((int32_t)p->coarse - 64) * 65536 + ((int32_t)p->fine - 64) * 65536 / 100;
    semis_q16 += stretch_cents(tone->pitch_curve, key) * 65536 / 100;
    if (p->random_pitch) {                                             /* uniform +-value/2 cents per note */
        static uint32_t rs = 0x2545F491u;
        int32_t r = (int32_t)(sc_rand(&rs) >> 16) - 32768;             /* -32768..32767 */
        semis_q16 += (int32_t)(((int64_t)r * p->random_pitch * 65536) / (65536 * 100));
    }
    s->base_semis_q16 = semis_q16;
    /* level: tone x partial x velocity curve x drum level, all square law */
    uint8_t vc = p->tva_velo_curve < 10 ? p->tva_velo_curve : 0;
    int64_t g = la_sc_sq(tone->level);
    g = (g * la_sc_sq(p->level)) >> 15;
    g = (g * la_sc_sq(sc_velocity_curves[vc][(vel & 127) < 3 ? 3 : vel & 127])) >> 15;   /* (1-2: tva_level sets the level) */
    if (drum) g = (g * la_sc_sq(drum_level)) >> 15;
    {
        int32_t b = bias_db10(p->tva_bias_point, p->tva_bias_level, key);       /* key scaling */
        if (b) g = (g * la_gain_q30((la_log_t)(((int64_t)b * Q24) / 60206))) >> 30;
    }
    s->static_gain_q15 = (int32_t)g;
    /* velocity on envelope depths and times (spec 2.4.2) */
    {
        uint8_t fvc = p->tvf_velo_curve < 10 ? p->tvf_velo_curve : 0;
        s->fdepth = depth_vel(p->tvf_env_depth, p->tvf_cutoff_velo, sc_velocity_curves[fvc][vel & 127]);
        s->pdepth = p->penv_velo >= 64 ? depth_vel(p->penv_depth, p->penv_velo, vel) : p->penv_depth * 256;
        uint32_t ka = tkf_mul(p->tva_tkf14, key), ka5 = tkf_mul(p->tva_tkf5, key);
        uint32_t kff = tkf_mul(p->tvf_tkf14, key), kf5 = tkf_mul(p->tvf_tkf5, key);
        uint32_t kp = tkf_mul(p->penv_tkf14, key), kp5 = tkf_mul(p->penv_tkf5, key);
        uint32_t va12 = tvel_mul(p->tva_time_velo12, vel), va35 = tvel_mul(p->tva_time_velo35, vel);
        uint32_t vf12 = tvel_mul(p->tvf_time_velo12, vel), vf35 = tvel_mul(p->tvf_time_velo35, vel);
        uint32_t vp = tvel_mul(p->penv_time_velo, vel);
        for (int i = 0; i < 5; i++) {
            s->tmul_a[i] = (uint32_t)(((uint64_t)(i < 4 ? ka : ka5) * (i < 2 ? va12 : va35)) >> 16);
            s->tmul_f[i] = (uint32_t)(((uint64_t)(i < 4 ? kff : kf5) * (i < 2 ? vf12 : vf35)) >> 16);
            s->tmul_p[i] = (uint32_t)(((uint64_t)(i < 4 ? kp : kp5) * vp) >> 16);
        }
    }
    int32_t pan = ((int32_t)p->pan - 64) + (drum ? drum_pan : 0);
    s->pan = (int16_t)(pan < -64 ? -64 : pan > 63 ? 63 : pan);
    /* TVF */
    s->ftype = p->tvf_type == 0 ? 0 : p->tvf_type == 1 ? 1 : 2;
    {
        int32_t c = (int32_t)p->tvf_cutoff << 16;                       /* cutoff index; keyfollow, envelope and LFO add on this scale */
        int32_t kfp = ((int32_t)p->tvf_keyfollow - 64) * 10;           /* percent per key around E4 */
        int32_t dk = (int32_t)key - 64;
        if (p->tvf_kf_curve == 2) dk = 0;
        else if (p->tvf_kf_curve == 1) dk = dk < 0 ? 0 : (dk * 13) / 10;
        c += (int32_t)(((int64_t)dk * kfp * 65536) / 100);
        s->cut_base_q16 = c;
    }
    /* resonance: damping q = max(0.15, min(res, limit) / 64), the limit set by the
     * highest cutoff index the filter envelope can reach (fixed for the note) */
    {
        uint8_t lmax = p->tvf_L1;
        const uint8_t *L = &p->tvf_L1;
        for (int i = 1; i < 4; i++) if (L[i] > lmax) lmax = L[i];
        if (p->tvf_L5 > lmax) lmax = p->tvf_L5;
        int32_t fpk = cutoff_f(s->cut_base_q16 + (fenv_semis(s, lmax) >> 8));
        int32_t li = (2 * fpk + 255) >> 8;
        uint8_t res = p->tvf_resonance & 127, lim = sc_tvf_res_limit[li > 255 ? 255 : li];
        int32_t q = (int32_t)(res < lim ? res : lim) * 256;
        s->q_q14 = q < 2458 ? 2458 : q;
        /* stable while f^2 + 2 f q < 4: f < sqrt(q^2 + 4) - q (with a margin) */
        s->fmax_q14 = (int32_t)isqrt_u32((uint32_t)((int64_t)s->q_q14 * s->q_q14 + ((int64_t)39 << 28) / 10)) - s->q_q14;
        s->lp = s->bp = 0;
    }
    /* envelopes: TVA levels square law, TVF in index steps, pitch in cents */
    s->aenv.seg = 0; s->fenv.seg = 0; s->penv.seg = 0;
    s->aenv.value = 0;
    env_seg(&s->aenv, tva_level(s, 0), p->tva_T1, s->tmul_a[0]);
    s->fenv.value = 0;
    env_seg(&s->fenv, fenv_semis(s, p->tvf_L1), p->tvf_T1, s->tmul_f[0]);
    s->penv.value = penv_semis(s, p->penv_L0);
    env_seg(&s->penv, penv_semis(s, p->penv_L1), p->penv_T1, s->tmul_p[0]);
    lfo_init(&s->lfo1, tone->lfo1_wave, lrate, ldelay, tone->lfo1_fade, key * 7u + 1u);
    lfo_init(&s->lfo2, p->lfo2_wave, p->lfo2_rate, p->lfo2_delay, p->lfo2_fade, key * 13u + 3u);
    return 1;
}

/* TVA breakpoint i (0..3 = L1..L4) as an envelope target, Q24 of the static gain.
 * Reference side: the chip's breakpoint level E = velocity x tone x partial x L^2
 * (full scale 32767) is an 8-bit value, multiples of 128, at least 128 unless the
 * breakpoint is 0; velocities 1 and 2 skip that floor. (Our substitutes' sample
 * levels are not in E; the SC-55's are.) */
static int32_t tva_level(const la_sc_t *s, int i)
{
    const uint8_t *L = &s->p->tva_L1;
    int32_t sq = la_sc_sq(L[i]);
    int32_t g = s->static_gain_q15;
    if (!sq || g <= 0) return (int32_t)((int64_t)sq << 9);
    if (s->vel <= 2)                                   /* velocity 1-2: attack to 126, then down to 0 */
        return i == 0 ? (int32_t)(((int64_t)126 << 24) / g) : 0;
    int32_t e = (int32_t)(((int64_t)g * sq) >> 15);                        /* Q15 */
    e = e < 128 ? 128 : e & ~127;
    return (int32_t)(((int64_t)e << 24) / g);
}

static void advance(la_sc_t *s)
{
    const sc_partial_t *p = s->p;
    /* TVA: L1 -> L2 -> L3 -> L4 sustain; L4 = 0 ends the note after T4 */
    if (s->aenv.seg < 4 && s->aenv.ticks == 0) {
        s->aenv.seg++;
        const uint8_t *T = &p->tva_T1;
        if (s->aenv.seg < 4) env_seg(&s->aenv, tva_level(s, s->aenv.seg), T[s->aenv.seg], s->tmul_a[s->aenv.seg]);
        else if (p->tva_L4 == 0) s->aenv.seg = 6;
    }
    if (s->fenv.seg < 4 && s->fenv.ticks == 0) {
        s->fenv.seg++;
        const uint8_t *T = &p->tvf_T1, *L = &p->tvf_L1;
        if (s->fenv.seg < 4) env_seg(&s->fenv, fenv_semis(s, L[s->fenv.seg]), T[s->fenv.seg], s->tmul_f[s->fenv.seg]);
    }
    if (s->penv.seg < 4 && s->penv.ticks == 0) {
        s->penv.seg++;
        const uint8_t *T = &p->penv_T1;
        if (s->penv.seg < 3) {
            env_seg(&s->penv, penv_semis(s, (&p->penv_L1)[s->penv.seg]), T[s->penv.seg], s->tmul_p[s->penv.seg]);   /* L2, L3 */
        } else if (s->penv.seg == 3) {
            env_seg(&s->penv, 0, T[3], s->tmul_p[3]);                      /* L4 = 0: nominal pitch */
        }
    }
}

void la_sc_release(la_sc_t *s)
{
    if (!s->wave || s->aenv.seg >= 5) return;
    const sc_partial_t *p = s->p;
    s->aenv.seg = 5; env_seg(&s->aenv, 0, p->tva_T5, s->tmul_a[4]);
    s->fenv.seg = 5; env_seg(&s->fenv, fenv_semis(s, p->tvf_L5), p->tvf_T5, s->tmul_f[4]);
    s->penv.seg = 5; env_seg(&s->penv, penv_semis(s, p->penv_L5), p->penv_T5, s->tmul_p[4]);
}

/* ---- render ---------------------------------------------------------------- */

/* Linear QOAX sample (15-bit scale) x wave attenuation gain -> 14 + 3 bit domain,
 * exact in 32-bit multiplies (wg = wg_hi << 14 | wg_lo, wg >= 0). */
static inline int32_t qx_lin_scale(uint32_t word, int32_t wg_hi, int32_t wg_lo)
{
    int32_t s = (int16_t)word;
    return s * wg_hi + ((s * wg_lo) >> 14);
}

static inline int32_t word_lin(const la_wave_t *w, const int16_t *pcm, uint32_t idx, int32_t add)
{
    uint32_t word = (uint16_t)pcm[w->offset + idx];
    int32_t v;
    if (w->codec == LA_CODEC_LA32LOG) {
        int32_t att = (int32_t)(32787u - (word & 0x7FFFu)) * 2 + add;
        v = la32_log_to_lin_boost(att);                                /* 14 + 3 bit scale (+ headroom) */
        return (word >> 15) ? -v : v;
    }
    v = (int32_t)(int16_t)word * 4;
    return v;
}

/* next sample index: wraps at the loop end, holds at the last sample of a one-shot */
static inline uint32_t next_idx(const la_wave_t *w, uint32_t i)
{
    uint32_t n = i + 1;
    if (w->loop_len) return n >= w->loop_start + w->loop_len ? w->loop_start : n;
    return n < w->length ? n : w->length - 1;
}

void la_sc_qx_prepare(la_sc_t *s, const la_bank_t *bank)
{
    if (!s->wave || s->qx_on || !bank || s->wave->codec != LA_CODEC_QOAX) return;
    const la_wave_t *w = s->wave;
    if (!w->loop_len && s->base + (s->pos >> 16) + 1 >= w->length) return;
    la_qx_rd_t *r = la_qx_rd_alloc();
    if (!r) return;
    la_qx_rd_start(r, bank->code + w->offset, w->length, w->loop_len ? w->loop_start : w->length,
                   la_bank_qx_snap(bank, w));
    s->qx = r;
    s->qx_on = 1;
    s->cvalid = 0;
}

int la_sc_render(la_sc_t *s, const la_sc_mod_t *m, int32_t *out, int aborting)
{
    if (!s->wave) return 0;
    const sc_partial_t *p = s->p;
    const la_wave_t *w = s->wave;
    const int16_t *pcm = m->bank->pcm;

    env_tick(&s->aenv); env_tick(&s->fenv); env_tick(&s->penv);
    advance(s);
    if (s->aenv.seg == 6 || (s->aenv.seg == 5 && s->aenv.ticks == 0)) return 0;
    int32_t l1 = lfo_tick(&s->lfo1), l2 = lfo_tick(&s->lfo2);

    /* pitch (semitones Q16): base + pitch env + LFOs (+ mod wheel on LFO1) + bend + tune */
    int32_t vib_dc = (int32_t)sc_pitch_lfo_decicents[p->pitch_lfo1_depth & 127] + (m->mod * m->mod_dest * 6000) / 16129;   /* deci-cents; full CC1 = 600/127 cents x depth (+-47 at the default 10) */
    int64_t semis = s->base_semis_q16 + (s->penv.value >> 8)
                  + ((int64_t)la_mul_s17_sr15(l1, vib_dc) * 65536) / 1000
                  + ((int64_t)la_mul_s17_sr15(l2, sc_pitch_lfo_decicents[p->pitch_lfo2_depth & 127]) * 65536) / 1000
                  + (((int64_t)(m->bend + m->tune) * 12) >> 8);
    /* the chip cannot play a zone lower than about 34.6 semitones below its root (measured) */
    int64_t floor_semis = ((int64_t)s->zroot << 16) - 2267546;
    if (semis < floor_semis) semis = floor_semis;
    /* rate = 2^((semis - 69)/12 - wave root) */
    la_log_t lr = (la_log_t)(((semis - (69 << 16)) * 256) / 12) - w->root_pitch;
    s->inc = la_exp2_u32(lr + (16 << 24));

    /* amplitude: envelope x static x part (Q30), ramped over the block */
    int64_t a = ((int64_t)s->aenv.value >> 9);                                   /* Q15 */
    a = (a * s->static_gain_q15) >> 15;
    a = (a * m->part_gain_q15) >> 15;
    if (p->tva_lfo1_depth || p->tva_lfo2_depth) {
        /* amplitude modulation index depth/50 (measured), LFOs add, bit 7 inverts */
        int32_t d1 = (p->tva_lfo1_depth & 127) * ((p->tva_lfo1_depth & 128) ? -1 : 1);
        int32_t d2 = (p->tva_lfo2_depth & 127) * ((p->tva_lfo2_depth & 128) ? -1 : 1);
        int64_t am = 32768 + ((int64_t)l1 * d1 + (int64_t)l2 * d2) / 50;     /* Q15 */
        if (am < 0) am = 0;
        a = (a * am) >> 15;
    }
    int32_t target = (int32_t)(a << 15);                                           /* Q30 */
    if (aborting) target = 0;
    if (!s->amp_init) { s->amp = target; s->amp_init = 1; }
    int32_t step = (target - s->amp) / (int32_t)LA_BLOCK;

    /* filter coefficient, once per block */
    if (s->ftype < 2) {
        int32_t c = s->cut_base_q16 + (s->fenv.value >> 8);
        if (p->tvf_lfo1_depth || p->tvf_lfo2_depth) {
            /* bit 7 = inverted; semitones = table / 256 (measured) */
            int32_t d1 = tvf_lfo_semis_q16(p->tvf_lfo1_depth) * ((p->tvf_lfo1_depth & 128) ? -1 : 1);
            int32_t d2 = tvf_lfo_semis_q16(p->tvf_lfo2_depth) * ((p->tvf_lfo2_depth & 128) ? -1 : 1);
            c += (int32_t)(((int64_t)l1 * d1 + (int64_t)l2 * d2) >> 15);
        }
        int32_t f = cutoff_f(c);
        s->f_q14 = f < s->fmax_q14 ? f : s->fmax_q14;
    }

    int32_t amp = s->amp;
    int32_t wg = w->codec == LA_CODEC_QOAX ? la32_log_to_lin_boost(s->wave_att) : 0;
    int32_t wg_hi = wg >> 14, wg_lo = wg & 0x3FFF;
    if (s->pos >= 0x80000000u) { s->pos -= 0x80000000u; s->base += 0x8000u; }   /* a wave past 65 535 samples (desktop bank) */
    for (uint32_t i = 0; i < LA_BLOCK; i++) {
        uint32_t idx = s->base + (s->pos >> 16);
        if (w->loop_len) {
            uint32_t end = w->loop_start + w->loop_len;
            if (idx >= end) {
                uint32_t fr = s->pos & 0xFFFFu;
                while (idx >= end) idx -= w->loop_len;
                s->base = idx & ~0x7FFFu;
                s->pos = ((idx - s->base) << 16) | fr;
            }
        } else if (idx + 1 >= w->length) {
            for (; i < LA_BLOCK; i++) out[i] = 0;
            s->wave = NULL;
            return 1;
        }
        /* 4-point interpolation (SC-55 kernel, 7-bit fraction) over idx-1 .. idx+2 */
        uint32_t i2 = next_idx(w, idx), i3 = next_idx(w, i2);
        if (w->codec == LA_CODEC_QOAX) {                           /* coded: the reader's window, in play order */
            la_qx_rd_t *r = s->qx;
            if (!s->qx_on) {
                if (!(r = s->qx = la_qx_rd_alloc())) {           /* (all readers in use) */
                    for (; i < LA_BLOCK; i++) out[i] = 0;
                    s->wave = NULL;
                    return 1;
                }
                const la_bank_t *b = m->bank;
                la_qx_rd_start(r, b->code + w->offset, w->length, w->loop_len ? w->loop_start : w->length,
                               la_bank_qx_snap(b, w));
                s->qx_on = 1;
                s->cvalid = 0;
            }
            if (!s->cvalid) {
                for (int k = 0; k < 4; k++) s->cv[k] = qx_lin_scale(r->win[k], wg_hi, wg_lo);
                s->cvalid = 1;
            }
        } else if (s->cvalid && idx == s->ci) {
        } else if (s->cvalid && idx == next_idx(w, s->ci)) {
            s->cv[0] = s->cv[1]; s->cv[1] = s->cv[2]; s->cv[2] = s->cv[3];
            s->cv[3] = word_lin(w, pcm, i3, s->wave_att);
        } else {
            s->cv[0] = word_lin(w, pcm, idx ? idx - 1 : 0, s->wave_att);
            s->cv[1] = word_lin(w, pcm, idx, s->wave_att);
            s->cv[2] = word_lin(w, pcm, i2, s->wave_att);
            s->cv[3] = word_lin(w, pcm, i3, s->wave_att);
            s->cvalid = 1;
        }
        s->ci = idx;
        const int32_t *k4 = sc_interp_w[(s->pos >> 9) & 0x7F];
        int32_t x = (int32_t)(((int64_t)s->cv[0] * k4[0] + (int64_t)s->cv[1] * k4[1]
                             + (int64_t)s->cv[2] * k4[2] + (int64_t)s->cv[3] * k4[3]) >> 14);
        s->pos += s->inc;
        if (w->codec == LA_CODEC_QOAX) {
            uint32_t n = s->base + (s->pos >> 16) - idx;
            if (n >= 4) {                                          /* the window passed over whole */
                la_qx_rd_step(s->qx, n);
                for (int k = 0; k < 4; k++) s->cv[k] = qx_lin_scale(s->qx->win[k], wg_hi, wg_lo);
            } else
                for (; n; n--) {
                    la_qx_rd_step(s->qx, 1);
                    s->cv[0] = s->cv[1]; s->cv[1] = s->cv[2]; s->cv[2] = s->cv[3];
                    s->cv[3] = qx_lin_scale(s->qx->win[3], wg_hi, wg_lo);
                }
        }
        if (s->ftype < 2) {
            /* Chamberlin state-variable filter (SC-55): lp += f bp; hp = x - lp - q bp; bp += f hp */
            s->lp += (int32_t)(((int64_t)s->f_q14 * s->bp) >> 14);
            int32_t hp = x - s->lp - (int32_t)(((int64_t)s->q_q14 * s->bp) >> 14);
            s->bp += (int32_t)(((int64_t)s->f_q14 * hp) >> 14);
            x = s->ftype == 0 ? s->lp : hp;
        }
        amp += step;
        out[i] = (int32_t)(((int64_t)x * amp) >> 30);
    }
    s->amp = target;
    if (aborting && target == 0) return 0;
    return 1;
}
