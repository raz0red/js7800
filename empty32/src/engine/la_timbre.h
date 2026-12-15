/* MT-32 timbre parameter layout and the compiler that turns raw parameter
 * bytes plus a note into engine constants, following the clean-room LA32
 * behaviour specification (ADR-0004).
 *
 * Units used in the compiled partial:
 *   pitch          Q8.24 octaves relative to A4
 *   amplitude A    Q16 "units" of 1/16 octave (0.376 dB); 255 units = full scale
 *   cutoff C       Q16 units of 1/16 octave; 128 = the oscillator frequency
 */
#ifndef LA_TIMBRE_H
#define LA_TIMBRE_H

#include "la_fixed.h"
#include "la_env.h"
#include "la_bank.h"

/* Common parameters (14 bytes) */
enum {
    LA_TC_NAME       = 0,     /* 10 ASCII */
    LA_TC_STRUCT12   = 10,    /* 0..12 -> structure 1..13 for partials 1&2 */
    LA_TC_STRUCT34   = 11,
    LA_TC_MUTE       = 12,    /* partial mask: bit n set = partial n+1 on */
    LA_TC_ENVMODE    = 13,    /* 0 normal, 1 no sustain */
    LA_TIMBRE_COMMON = 14
};

/* Partial parameters (58 bytes each, four partials) */
enum {
    LA_TP_PITCH_COARSE = 0,   /* 0..96 = C1..C9 */
    LA_TP_PITCH_FINE   = 1,   /* 0..100 = -50..+50 cents */
    LA_TP_PITCH_KF     = 2,   /* 0..16 */
    LA_TP_BENDER       = 3,
    LA_TP_WAVEFORM     = 4,   /* synth: 0 square, 1 sawtooth */
    LA_TP_PCM_WAVE     = 5,
    LA_TP_PW           = 6,
    LA_TP_PW_VELO      = 7,   /* 0..14 = -7..+7 */
    LA_TP_PENV_DEPTH   = 8,
    LA_TP_PENV_VELO    = 9,
    LA_TP_PENV_TKF     = 10,
    LA_TP_PENV_T1      = 11,  /* 4 times */
    LA_TP_PENV_L0      = 15,  /* 5 levels */
    LA_TP_LFO_RATE     = 20,
    LA_TP_LFO_DEPTH    = 21,
    LA_TP_LFO_MOD      = 22,
    LA_TP_TVF_CUTOFF   = 23,
    LA_TP_TVF_RES      = 24,
    LA_TP_TVF_KF       = 25,
    LA_TP_TVF_BIAS_PT  = 26,
    LA_TP_TVF_BIAS_LVL = 27,
    LA_TP_TVF_ENV_DEPTH= 28,
    LA_TP_TVF_ENV_VELO = 29,
    LA_TP_TVF_ENV_DKF  = 30,
    LA_TP_TVF_ENV_TKF  = 31,
    LA_TP_TVF_T1       = 32,  /* 5 times */
    LA_TP_TVF_L1       = 37,  /* 4 levels */
    LA_TP_TVA_LEVEL    = 41,
    LA_TP_TVA_VELO     = 42,
    LA_TP_TVA_BIAS_PT1 = 43,
    LA_TP_TVA_BIAS_LVL1= 44,
    LA_TP_TVA_BIAS_PT2 = 45,
    LA_TP_TVA_BIAS_LVL2= 46,
    LA_TP_TVA_TKF      = 47,
    LA_TP_TVA_VF       = 48,
    LA_TP_TVA_T1       = 49,  /* 5 times */
    LA_TP_TVA_L1       = 54,  /* 4 levels */
    LA_PARTIAL_RAW     = 58
};

#define LA_TIMBRE_RAW   (LA_TIMBRE_COMMON + 4 * LA_PARTIAL_RAW)   /* 246 */
#define LA_TIMBRE_SLOT  256

#define LA_UNIT         65536                                     /* Q16 unit */

enum { LA_PT_OFF = 0, LA_PT_SYNTH = 1, LA_PT_PCM = 2, LA_PT_STRING = 3 };   /* STRING: GM hybrid only */

#define LA_STR_MAX  1168         /* string delay (samples): one period of 27.5 Hz plus margin */

enum {
    LA_PAIR_MIX = 0,         /* first + second */
    LA_PAIR_RING_P1 = 1,     /* first + (first x second) */
    LA_PAIR_STEREO = 2,      /* independent, panned apart */
    LA_PAIR_RING = 3         /* first x second */
};

typedef struct {
    uint8_t p1;
    uint8_t p2;
    uint8_t mode;
} la_structure_t;

extern const la_structure_t la_structures[13];

typedef struct {
    uint8_t   type;          /* LA_PT_* */
    uint8_t   saw;           /* synth: sawtooth (square x cosine, oscillator an octave down) */
    uint8_t   noise;         /* GM hybrid synth: white noise through a band-pass at the TVF cutoff (waveform bit 2) */
    uint8_t   dc_block;      /* GM hybrid: the partial's DC removed in proportion to its TVA (la_partial.c) */
    int16_t   nz_damp_q14;   /* its band-pass damping 1/Q (resonance 0..30 -> 2.0 .. 0.1) */
    uint8_t   nz_blue;       /* GM hybrid noise partial, waveform bit 3: blue (differenced white), no band-pass, no formants */
    uint8_t   bender;
    uint8_t   pw;            /* PW' 0..255 */
    uint8_t   res;           /* 0..30 */
    uint8_t   no_sustain;
    la_log_t  pitch;         /* Q8.24 octaves rel A4 (keyfollow, coarse, fine, key shift) */
    la_envp_t penv;          /* Q8.24 octaves */
    uint32_t  lfo_inc;       /* triangle phase increment per control tick */
    la_log_t  lfo_depth;     /* Q8.24 octaves peak */
    int32_t   lfo_sens;      /* 0..100 */
    int32_t   c_base;        /* Q16 units */
    int32_t   c_max;         /* Q16 units */
    la_envp_t fenv;          /* Q16 offset units */
    la_envp_t aenv;          /* Q16 absolute amplitude units */
    int32_t   res_amp_q15;   /* resonance sine amplitude relative to the plateau (Q15) */
    uint8_t   res_k;         /* resonance decay step: (4k + h) / 16 octave per ring cycle */
    int32_t   tva_static;    /* fixed A_base attenuations (units) */
    int32_t   vol0;          /* volume attenuation the targets were compiled with */
    uint8_t   skip_vol;
    uint8_t   no_interp;     /* ring-mod slave PCM: nearest sample, no interpolation */
    uint8_t   hires;         /* GM mode: LA_GM_EXTRA_BITS more output resolution */
    uint8_t   pcm_filter;    /* GM mode: PCM through a 2-pole low-pass at f_note x 2^((C-128)/16) */
    uint8_t   vowel;         /* GM mode: synth partial through vowel formants (0 = none) */
    int16_t   fm_a1[3], fm_a2[3], fm_g[3], fm_gain[3];   /* formant band-passes, Q14 */
    uint8_t   fm_breath;     /* a noise partial passes the formants too (aspiration) */
    int16_t   fm_tilt_k;     /* one-pole low-pass before the formants (a glottal tilt), Q15 (0: none) */
    uint8_t   fm_mode;       /* formant topology (la_timbre.c vowel_mode): 0 parallel, 2 cascade, 3 cascade F1 F2 + parallel F3 */
    const la_wave_t *wave;   /* PCM only */
    uint16_t  ref_pitch;     /* MT-32 PCM: the reference wave's pitch value at key 60, coarse C4 (0 = none) */
    /* struck/plucked string (GM hybrid): a synth partial's bytes reread */
    la_log_t  str_t60;       /* Q8.24 log2 of the fundamental's T60 (s) at this key */
    int32_t   str_damp_q15;  /* loop filter: share of the 3-tap average (more = high harmonics die faster) */
    int32_t   str_hammer_w;  /* hammer contact (samples, key and velocity included) */
    int32_t   str_pos_q15;   /* hammer position as a fraction of the string (0 = no comb) */
    int32_t   str_click_q15; /* strike impulse relative to the pulse (velocity included) */
    int32_t   str_noise_q15; /* pick noise into the string, relative to the pulse (velocity included) */
    uint32_t  str_noise_n;   /* pick noise length (samples), fading out linearly */
    int32_t   str_noise_k;   /* pick noise 2-pole low-pass coefficient, Q15 (32768: off) */
    uint32_t  str_hold_n;    /* hold: from this many samples after the strike the loop stops damping (0: never) */
    la_log_t  str_t60_hold;  /* ... and decays with this T60, every harmonic alike (a sampled loop's frozen spectrum) */
    uint8_t   str_stiff;     /* stiffness code (inharmonicity, la_disp_table.h; 0: an ideal string) */
    la_log_t  str_t60_damper;/* released: the fundamental's T60 under the damper, Q8.24 log2 s (0: the TVA's release only) */
    uint32_t  str_noise_kd;  /* soundboard knock: the noise low-pass coefficient's factor a sample, Q30 (0: fixed) */
    int32_t   str_eq_f, str_eq_q, str_eq_k;   /* excitation band: SVF 2 sin(pi fc / fs) Q15, 1/Q Q14, gain Q12 (f 0: off) */
    int32_t   str_hp_a;      /* static output high-pass, two one-poles: pole a, Q15 (0: off) */
    uint8_t   str_hp_n;      /* ... its one-pole count: 2, or 4 (TVF T4 nonzero) */
    /* kept for introspection and tests */
    la_log_t  gain;          /* Q8.24 octaves at the attack peak: (A_base + L1 - 255) / 16 */
    la_log_t  cutoff;        /* Q8.24 log2 of the base cutoff in Hz at this note */
} la_partial_c;

/* GM hybrid: GS tone edits (NRPN, SysEx 40 1x 3x) translated from the SC-55 tone's
 * own parameters (la_synth.c): applied after the partial is compiled */
typedef struct {
    uint16_t att_q8, dec_q8, rel_q8;   /* envelope time multipliers (TVA and TVF), Q8 */
    uint16_t att_add, dec_add, rel_add;   /* ... and ticks added (an instant segment lengthened) */
    int8_t   cut_steps;                /* TVF cutoff, LA steps (lower only, as measured) */
    la_log_t vdepth_add;               /* pitch LFO depth added, Q8.24 octaves peak */
    uint32_t vrate_q8;                 /* pitch LFO rate multiplier, Q8 */
} la_hyb_edit_t;

typedef struct {
    uint8_t  note;           /* raw MIDI key (drives keyfollow and bias) */
    uint8_t  velocity;
    uint8_t  env_mode;
    int8_t   key_shift;      /* semitones, applied as a pitch offset */
    const la_bank_t *bank;
    int32_t  vol_att;        /* master + part volume + expression + rhythm level, units */
    uint8_t  skip_vol;       /* ring quirk: this partial ignores the volume terms */
    uint8_t  gm_banks;       /* GM mode: waveform bits 1..2 select a 128-slot PCM bank (slots 0..511) */
    uint8_t  hires;          /* GM mode: output at the GM bus resolution */
    uint8_t  gm_velocity;    /* GM mode: the SC-55's square-law velocity (set with gm_banks, and for hybrid timbres) */
    uint8_t  vowel;          /* GM mode: vowel formants for synth partials (0 = none) */
    uint8_t  pcm_tvf;        /* GM hybrid: PCM partials through their TVF cutoff (as the GM banks) */
    const la_hyb_edit_t *edit;   /* GM hybrid: GS tone edits (NULL: none) */
} la_note_ctx_t;

void la_partial_compile(const uint8_t *raw, uint8_t type, const la_note_ctx_t *ctx, la_partial_c *out);
/* GM hybrid: turn a compiled synth partial into a struck string (ADR-0008).
 * Its bytes are reread: TVF cutoff = T60 at C4 (8 s x 2^((v - 60) / 10)),
 * TVF keyfollow = T60 per octave (the TVF ratio table, as a falling
 * exponent), resonance = loop damping (0..30 -> 0..0.5), TVF envelope depth
 * = hammer hardness (contact at C4 4.5 .. 0.5 ms, halving every 12 + 6 x
 * (TVF envelope depth keyfollow 0..4) keys up, at most 6 ms), TVF envelope
 * velocity = softer (longer, square law, up to x5) at low velocity,
 * PW = hammer position (0..100 -> 0..0.39), PCM wave = strike click
 * (0..100 = 0..3 x the pulse peak, x velocity squared), TVF T1 = pick noise
 * level (0..100 = 0..1 x the pulse peak, x velocity), TVF T2 = its length
 * (0..100 ms, fading out). */
void la_string_compile(const uint8_t *raw, const la_note_ctx_t *ctx, la_partial_c *out);

/* Base amplitude A_base in Q16 units for a partial, note and velocity. */
int32_t la_tva_base_units(const uint8_t *raw, const la_note_ctx_t *ctx);
int32_t la_tva_static_att(const uint8_t *raw, const la_note_ctx_t *ctx);
int32_t la_tva_base_from(int32_t static_att, int32_t vol_att, uint8_t res);

void la_timbre_default(uint8_t *raw, const char *name, int square);

/* GM vowel formants: F1..F3 (Hz), bandwidths (Hz), relative gains (Q12) */
#define LA_GM_VOWELS 22
enum { LA_VOWEL_NONE = 0, LA_VOWEL_AH = 1, LA_VOWEL_OO = 2, LA_VOWEL_EE = 3, LA_VOWEL_OH = 4 };

#endif
