/* One partial following the LA32 behaviour specification (ADR-0004).
 *
 * Every sample is computed the LA32 way (spec 2.8): wave value in a log
 * attenuation domain (4096 units per octave), plus the TVA term and the
 * cutoff/resonance attenuations, converted back through a 13-bit exponent
 * table with an integer-truncating shift. The output is a signed 14-bit
 * integer per sample (about +-8191; square + resonance may exceed it).
 *
 * A synth partial builds its waveform from quarter-sine edges whose length is
 * set by the cutoff (no subtractive filter) plus a phase-locked resonance
 * sine; a PCM partial plays a bank wave stored as LA32 log words.
 */
#ifndef LA_PARTIAL_H
#define LA_PARTIAL_H

#include "la_fixed.h"
#include "la_env.h"
#include "la_timbre.h"
#include "la_sc.h"
#include "la_darken.h"

typedef struct {
    /* an LA32 partial's state, or (GM) an SC-55-style partial's: never both (is_sc), so they share
     * memory (280 bytes of 64 partials). Common to both: the fields after the union. */
    union {
        struct {
            la_partial_c  c;
            la_env_t      penv, fenv, aenv;
            /* synth wave generator */
            uint32_t      phase, inc;      /* internal oscillator phase (saw: one octave down) */
            uint32_t      quarter;         /* one quarter-sine edge in phase units (<= 2^30) */
            uint32_t      edge_k;          /* 2^54 / quarter */
            uint32_t      pos_len;         /* positive half-cycle length in phase units */
            int32_t       q_step, k_step, p_step;   /* per-sample glide of quarter, edge_k, pos_len */
            uint8_t       shape_init;
            int32_t       cut_att;         /* log units: main wave attenuation below C = 128 */
            int32_t       res_att;         /* log units: resonance start level (incl. fade / below-128 floor) */
            uint32_t      res_phase, res_inc;
            uint32_t      res_dec;         /* Q8 log units of decay since the half-cycle start */
            uint32_t      res_dec_step[2]; /* Q8 per sample, positive / negative half */
            uint8_t       region;          /* 0 positive half, 1 negative half */
            /* PCM */
            uint32_t      pcm_pos, pcm_inc;
            uint8_t       qx_on;           /* coded wave: the reader started */
            int32_t       pcm_att;         /* slot gain as log units */
            int32_t       flt_a, flt_s1, flt_s2;   /* GM PCM low-pass: coefficient (Q15) and states */
            int32_t       fm_x1, fm_x2, fm_y1[3], fm_y2[3];   /* GM vowel formants */
            int32_t       fm_tilt;                    /* their glottal-tilt low-pass, Q8 */
            /* string (GM hybrid): ring delay of LA_STR_MAX samples set by the synth */
            int16_t      *str_buf;                    /* LA_STR_MAX int16, or LA_STR_MAX / 2 int32 (wide) */
            uint32_t      str_w, str_D, str_n;        /* write index, integer delay, samples since the strike */
            uint32_t      str_len;                    /* ring length (samples) */
            uint32_t      str_age;                    /* samples since the strike (the hold) */
            int32_t       str_dx[2], str_dy[2];       /* stiffness all-passes (Q8, LA_DISP_M = 2) */
            int32_t       str_da;                     /* their coefficient, Q15 */
            uint8_t       str_wide;                   /* 32-bit ring, Q8 (short strings: no limit cycles) */
            int32_t       str_r1, str_r2, str_apx, str_apy;   /* Q8 */
            int32_t       str_b0, str_b1;             /* loop filter (gain folded in), Q30 */
            int32_t       str_c;                      /* fractional-delay all-pass, Q15 */
            uint32_t      str_W, str_P, str_einc;     /* hammer pulse length, comb offset, half-sine phase step */
            int32_t       str_A;                      /* hammer pulse amplitude, Q15 */
            uint8_t       str_init;
            uint8_t       str_mode;                   /* the loop's last set-up: 1 | held << 1 | damped << 2 */
            uint32_t      str_last_inc;               /* ... and its pitch (the set-up is skipped while both stay) */
            uint32_t      str_lfsr;                   /* pick noise generator */
            int32_t       str_nz1, str_nz2;           /* pick noise low-pass states (Q8) */
            uint32_t      str_nk;                     /* its coefficient while it contracts, Q30 */
            int32_t       dcb_ratio;                  /* GM hybrid DC removal: the waveform's DC over the TVA's amplitude (Q16) */
            uint16_t      dcb_n;                      /* ... blocks averaged so far */
            int32_t       dcb_lp;                     /* ... and the high-pass after it: its low-pass (Q8) */
            int32_t       dcb_A0, dcb_A1;             /* deferred dc_block linear TVA endpoints */
            int32_t       str_eqb, str_eql;           /* excitation band: state-variable band and low (Q8) */
            uint32_t      str_nq, str_nr, str_nqa, str_nra;   /* its fade: quotient, remainder, their steps */
            int32_t       str_hx[4], str_hy[4];       /* output high-pass states (Q8) */
            uint32_t      nz_lfsr;                    /* noise partial: generator */
            int32_t       nz_lp, nz_bp, nz_f;         /* its state-variable band-pass: states, 2 sin(pi fc / fs) Q15 */
            /* amplitude: TVA value A (Q16 units), interpolated per sample */
            int32_t       amp, amp_step;
            uint8_t       amp_init;
            /* LFO */
            uint32_t      lfo_phase;
        };
        la_sc_t   sc;
    };
    uint8_t       lfo_on;
    uint8_t       alive;
    uint8_t       released;
    uint8_t       aborting;        /* stolen: fastest ramp down, then freed */
    uint8_t       is_sc;           /* GM: SC-55-style partial (its state in sc, over the LA32 state) */
    uint8_t       shed;            /* GM: being shed (masked, over the CPU budget): fading out */
    uint16_t      shed_g;          /* ... its gain, Q15, falling to 0 over two blocks */
    uint32_t      lvl;             /* GM: its output level, sum |x| a block, smoothed (set by the synth) */
    la_darken_t   dk;              /* GM hybrid: dynamic darkening (la_darken.h) */
    la_qx_rd_t   *qx;              /* coded waves: this slot's sample reader (set by the synth) */
} la_partial_t;

typedef struct {
    la_log_t bend;               /* octaves */
    la_log_t tune;               /* master tune, octaves */
    la_log_t mod;                /* CC1 / 127 in Q24 */
    int32_t  vol_att;            /* master + part volume + expression (+ rhythm level), units */
    const la_bank_t *bank;
    uint8_t  defer_formant;      /* synth runs la_partial_formant() once per shared voice pair */
    uint8_t  defer_dcb;          /* synth runs la_partial_dc_block() once per shared voice pair */
    uint8_t  worker;             /* 0 = primary core, 1 = worker core (isolated strike cache) */
    int32_t  share_str_A;        /* >0: reuse unison partner's strike amplitude, skip pre-run */
} la_part_mod_t;

void la_partial_start(la_partial_t *p, const la_partial_c *c);
void la_partial_release(la_partial_t *p);
void la_partial_abort(la_partial_t *p);
/* Renders LA_BLOCK samples (signed 14-bit scale) into out; returns 0 once the partial has ended. */
int  la_partial_render(la_partial_t *p, const la_part_mod_t *m, int32_t *out);
void la_partial_formant(la_partial_t *p, int32_t *out);
void la_partial_dc_block(la_partial_t *p, int32_t *out, int32_t A0, int32_t A1);
void la_partial_qx_prepare(la_partial_t *p, const la_bank_t *bank);
void la_strike_cache_reset(void);

#define LA_GM_EXTRA_BITS 3       /* GM mode: partial output in 14 + 3 bit scale */

/* builds la32_log_to_lin's table (8 KB of RAM): la_init, la_partial_start and la_sc_start call it */
void la32_tables_init(void);
/* log-domain value (4096 units per octave) -> linear magnitude, 13-bit mantissa >> octaves */
int32_t la32_log_to_lin(int32_t v);
/* the same with LA_GM_EXTRA_BITS more resolution (GM paths) */
int32_t la32_log_to_lin_hi(int32_t v);
/* the same with headroom: up to 4 octaves above unity (SC-55-style voices) */
int32_t la32_log_to_lin_boost(int32_t v);

#endif
