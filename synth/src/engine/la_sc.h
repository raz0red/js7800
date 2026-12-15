/* SC-55-style partial for GM/GS mode (ADR-0006), from the clean-room SC-55
 * behaviour reference: a key-split sample player with pitch envelope, a
 * resonant 2-pole TVF (low/high-pass or bypass), a 5-segment TVA (linear or
 * exponential segments, square-law levels, velocity curves) and two LFOs.
 * Samples are our substitutes; the output scale matches the GM path (14 + 3
 * bit). MT-32 mode never uses this. */
#ifndef LA_SC_H
#define LA_SC_H

#include "la_fixed.h"
#include "la_bank.h"
#include "../gs/sc55_data.h"

typedef struct {
    int32_t  value;        /* Q24: amplitude (TVA), semitones (TVF), cents (pitch) */
    int32_t  target;
    int32_t  step;         /* linear: per tick */
    int32_t  coef;         /* exponential: Q24 retention per tick */
    uint16_t ticks;
    uint8_t  seg;          /* 0..3 ramping to L1..L4, 4 sustain, 5 release, 6 done */
    uint8_t  expo;
} la_sc_env_t;

typedef struct {
    uint32_t phase, inc;
    uint16_t delay, fade, t;      /* ticks */
    uint8_t  wave;
    uint32_t rnd;
    int32_t  hold;                /* sample and hold value (Q15) */
} la_sc_lfo_t;

typedef struct {
    const sc_tone_t    *tone;
    const sc_partial_t *p;         /* -> pc: the tone partial's parameters, copied at the start */
    sc_partial_t        pc;        /* (the render reads them each block: RAM, not the 66 KB tone table in flash) */
    const la_wave_t    *wave;
    uint8_t  key, vel, drum;
    int32_t  base_semis_q16;      /* note pitch in semitones (MIDI scale), Q16 */
    int32_t  static_gain_q15;     /* tone x partial x velocity x drum level (square law) */
    int16_t  pan;                 /* -64..+63 partial (+ drum note) pan */
    uint8_t  note_off_ok;         /* drums: responds to note-off */
    la_sc_env_t penv, fenv, aenv;
    uint32_t tmul_a[5], tmul_f[5], tmul_p[5];   /* Q16 time multipliers per segment (keyfollow, velocity) */
    int32_t  fdepth;              /* TVF envelope depth after velocity (x 256) */
    int32_t  pdepth;              /* pitch envelope depth after velocity (x 256) */
    la_sc_lfo_t lfo1, lfo2;
    /* sample playback */
    uint32_t pos, inc;            /* 16.16, the integer part from base (waves past 65 535 samples) */
    uint32_t base;
    uint32_t ci;                  /* 4-point interpolation: index of cv[1] */
    int32_t  cv[4];               /* decoded samples idx-1 .. idx+2 */
    uint8_t  cvalid;
    uint8_t  qx_on;               /* coded wave: the reader started */
    la_qx_rd_t *qx;               /* coded waves: this slot's sample reader (set by the synth) */
    uint8_t  zroot;               /* SC zone root key (pitch-down clamp) */
    int32_t  wave_att;
    /* filter (Chamberlin state variable, SC-55) */
    int32_t  lp, bp;               /* Chamberlin SVF state */
    int32_t  f_q14, q_q14, fmax_q14;   /* cutoff coefficient (per block), damping and stability ceiling (per note) */
    uint8_t  ftype;               /* 0 LP, 1 HP, 2 bypass */
    int32_t  cut_base_q16;        /* cutoff in MIDI-note semitones, Q16 */
    int32_t  amp, amp_step;       /* Q30 per-sample amplitude ramp */
    uint8_t  amp_init;
} la_sc_t;

typedef struct {
    la_log_t bend;                /* octaves */
    la_log_t tune;                /* octaves */
    int32_t  mod;                 /* 0..127 */
    int32_t  mod_dest;            /* CC1 -> LFO1 pitch depth (GS 40 2x 04, default 10) */
    int32_t  part_gain_q15;       /* volume x expression x master (square law) */
    const la_bank_t *bank;
} la_sc_mod_t;

/* GS part tone edits (NRPN 01 08..66, SysEx 40 1x 30..37): signed steps added
 * to the tone's own parameters at note-on (0 = the tone as stored) */
typedef struct {
    int8_t vib_rate, vib_depth, vib_delay;   /* LFO1: rate, pitch depth, delay */
    int8_t cutoff, resonance;                /* TVF */
    int8_t attack, decay, release;           /* TVA and TVF envelope times (T1, T2-T4, T5) */
} la_sc_edit_t;

/* Set up a partial for tone partial index pi; returns 0 if it cannot sound. ed may be NULL. */
int  la_sc_start(la_sc_t *s, const sc_tone_t *tone, int pi, uint8_t key, uint8_t vel, const la_bank_t *bank,
                 int drum, uint8_t drum_level, int8_t drum_pan, uint8_t drum_flags, const la_sc_edit_t *ed);
void la_sc_release(la_sc_t *s);
/* Renders LA_BLOCK samples; returns 0 when finished. aborting: fast fade (stolen). */
int  la_sc_render(la_sc_t *s, const la_sc_mod_t *m, int32_t *out, int aborting);
void la_sc_qx_prepare(la_sc_t *s, const la_bank_t *bank);

/* Time keyfollow multiplier (Q16, 1.0 at key 60) for a tone's time keyfollow value */
uint32_t la_sc_time_kf_q16(uint8_t sv, uint8_t key);
/* Approximate attack (us) of a tone at a key: its samples' attack or its TVA T1, the longer */
uint32_t la_sc_attack_us(const sc_tone_t *tone, uint8_t key);
/* Resolve a GS bank / program to a tone index (variation -> bank & ~7 -> capital; 0xFFFF = silent). */
uint16_t la_sc_tone_for(uint8_t bank, uint8_t program);
/* Pan gains (Q14) for a signed pan -64..+63 (SC-55 law: near constant power, +5 dB at the edge). */
void la_sc_pan_gains(int32_t pan, int32_t *gl, int32_t *gr);
/* Square-law level: (v/127)^2 in Q15 */
static inline int32_t la_sc_sq(uint32_t v) { return (int32_t)((v * v * 32768u) / (127u * 127u)); }

#endif
