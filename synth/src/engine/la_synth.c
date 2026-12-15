/* Parts, patches, voices and the render loop.
 *
 * A voice is one note: up to four partials in two pairs, combined per the
 * timbre's structure. Partials are the unit of polyphony (32).
 */
#include <string.h>
#include "la.h"
#include "la_fixed.h"
#include "la_partial.h"
#include "la_reverb.h"
#include "la_body.h"
#include "la_sc_fx.h"
#include "la_timbre.h"
#include "mt32_midi.h"
#include "mt32_sysex.h"
#include "gm_keylevel_data.h"
#include "gs_synth_data.h"
#include "la_internal.h"
#include "mt32_presets.h"
#include "gm_presets.h"

/* ---------------------------------------------------------------------- */
/* MT-32 memory image                                                      */

static uint8_t g_patch_temp[LA_PARTS * LA_PATCH_TEMP_STRIDE];
static uint8_t g_rhythm_setup[LA_RHYTHM_KEYS * 4];
static uint8_t g_timbre_temp[8 * LA_TIMBRE_SLOT];
static uint8_t g_patch_mem[LA_PATCHES * 8];
static uint8_t g_timbre_mem[LA_MEM_TIMBRES * LA_TIMBRE_SLOT];
static uint8_t g_system[LA_SYSTEM_SIZE];


uint8_t *la_mem_patch_temp(void)    { return g_patch_temp; }
uint8_t *la_mem_rhythm_setup(void)  { return g_rhythm_setup; }
uint8_t *la_mem_timbre_temp(void)   { return g_timbre_temp; }
uint8_t *la_mem_patch_memory(void)  { return g_patch_mem; }
uint8_t *la_mem_timbre_memory(void) { return g_timbre_mem; }
uint8_t *la_mem_system(void)        { return g_system; }

/* ---------------------------------------------------------------------- */
/* Runtime state                                                           */

typedef struct {
    uint8_t  expr;             /* CC11 scaled 0..100 */
    la_log_t bend_log;         /* octaves */
    la_log_t mod;              /* CC1 as Q24 fraction */
    uint8_t  sustain;          /* CC64 */
    uint8_t  channel;          /* 0..15, 16 = off */
    uint8_t  used;             /* partials currently allocated to this part */
    uint8_t  reserve;
    /* GM/GS */
    uint8_t  rhythm;           /* part plays drums */
    uint8_t  bank_msb, bank_lsb, program;
    uint8_t  bank;             /* GM: the bank MSB latched at the last program change (GS) */
    uint8_t  rpn_msb, rpn_lsb;
    uint8_t  nrpn_msb, nrpn_lsb;
    uint8_t  param_nrpn;       /* GM: data entry goes to the NRPN (1) or the RPN (0) last selected */
    uint8_t  bend_range;       /* semitones (RPN 0), default 2 */
    la_log_t tune_log;         /* GM: RPN fine + coarse tune, octaves */
    uint8_t  fine_msb, fine_lsb, coarse;   /* GM: RPN 0/1 and 0/2 data (64 / 0x40 = centre) */
    int8_t   key_shift;        /* GM: GS part key shift (SysEx 40 1x 16), semitones */
    uint8_t  mono;             /* GM: mono mode (CC126, SysEx 40 1x 13 = 0) */
    la_sc_edit_t edit;         /* GM: GS tone edits (NRPN 01 xx, SysEx 40 1x 30..37) */
    int32_t  bend_raw;         /* last pitch bend, -8192..8191 */
    uint8_t  porta, porta_time, last_key;   /* GM: CC65, CC5, the last note played (portamento source) */
    uint8_t  porta_ctl;        /* GM: CC84 source key for the next note (0xFF none) */
    uint8_t  rx_nrpn;          /* GM: NRPN received (off at power-on, on after a GS reset) */
    uint8_t  vs_depth, vs_offset;   /* GM: velocity sense depth / offset (64 = as received) */
    uint8_t  key_lo, key_hi;   /* GM: key range */
    int8_t   scale[12];        /* GM: scale tuning C..B, cents (bulk dump only on the SC-55) */
    uint8_t  mod_dest;         /* GM: CC1 -> LFO1 pitch depth (40 2x 04, default 10: +-47 cents) */
    int32_t  rev_send;         /* Q15: GM CC91 / 127 */
    uint8_t  cc7, cc11, cc10;  /* GM: raw volume, expression, pan (square-law gains, SC pan) */
    uint8_t  mod_raw;          /* GM: CC1 0..127 */
    uint8_t  cc91, cc93;       /* GM: reverb and chorus send 0..127 */
} la_part_t;

typedef struct {
    la_partial_t *partial[4];  /* NULL when unused */
    uint8_t  pair_mode[2];
    int8_t   pair_sign[2];     /* the pair's output polarity, from its first partial's slot at the start (kept when one is shed) */
    uint32_t age;
    uint32_t t0;               /* render block at the note's start (GM steal score) */
    uint16_t cost;             /* GM: its CPU cost, cycles a sample (LA_GM_CPU_BUDGET) */
    uint32_t lvl;              /* GM: its output level, sum |l| + |r| a block, smoothed (shedding) */
    int32_t  comp, comp_tgt;   /* GM: its gain after a partial was shed, Q12 (4096: none), and where it goes */
    uint8_t  note;             /* original MIDI note */
    uint8_t  ikey;             /* MT-32 internal key: note-off releases ENV MODE 1 partials on key 0 */
    uint8_t  hyb;              /* GM: an LA timbre standing in for the SC-55 voice */
    uint8_t  off_pending;      /* GM: note-off held until the minimum gate has passed */
    uint32_t off_at;           /* ... the voice's age (blocks) at which it is acted on */
    la_log_t glide;            /* GM portamento: pitch offset still to travel (octaves Q24), toward 0 */
    la_log_t detune;           /* GM: scale tuning of the note (octaves Q24) */
    uint8_t  drum_level;       /* GM drums: the note's drum level (in the part's volume stage, as the SC-55) */
    int32_t  pg;               /* GM: the part gain (Q15) as it glides to the part's (volume changes ramp) */
    uint8_t  pg_set;
    la_log_t glide_step;       /* ... per block */
    uint32_t hyb_gain_q12;     /* hybrid: level offset above full scale, applied at the mix */
    uint8_t  drive;            /* hybrid: 0 off, 1..3 soft-clip drive x4 / x16 / x64, then a cabinet low-pass */
    int32_t  drv_s[8];         /* mono overdrive: pre-clip HP, prev input, cabinet LP x 4, post HP x 2 */
    int32_t  lc_k;             /* GM hybrid low cut (gm_lowcut_code): one-pole coefficient, Q15 (0 = off) */
    int32_t  lc_s[4];          /* ... its two low-passes per channel (Q8) */
    int32_t  drv_khp, drv_kcab, drv_kpost;   /* pre-clip high-pass, cabinet, post high-pass one-poles (Q15; post 0 = off) */
    int32_t  drv_rel;          /* post-drive release gain (Q15) */
    uint32_t drv_n;            /* samples since the strike (post-drive 1.5 ms ramp-in) */
    uint8_t  drv_hard;         /* clip shape: bit 0 hard (cubic knee, flat top), bit 1 mid scoop, bits 2-3 presence (+6/+9.5/+12 dB at 2 kHz) */
    int32_t  drv_sv[2];        /* mid scoop state-variable filter (low, band) */
    int32_t  drv_pv[2];        /* presence band (low, band) */
    int32_t  drv_pres_q8;      /* presence band gain (Q8): bits 2-3 of the shape x key (0 at C3, full from C4) */
    uint8_t  body, body_lvl;   /* hybrid: instrument body type (1..3, 0 none) and send (0..15, 8 = unity) */
    int32_t  trem_k;           /* hybrid: tremolo depth, Q15 (1 - trough gain; 0 off) */
    uint8_t  spread;           /* hybrid: stereo pair spread, pan steps either side of the part pan */
    uint32_t trem_inc, trem_ph;   /* its triangle: phase step per sample, phase */
    uint8_t  part;
    uint8_t  pan;              /* rhythm: key pan */
    uint8_t  held;
    uint8_t  sustained;        /* note-off seen while pedal down */
    uint8_t  active;
    uint8_t  dead;             /* voice finished during block render; freed on primary core */
    uint8_t  rev_on;           /* MT-32: patch / rhythm key reverb switch */
    int32_t  key_att;          /* rhythm: key output level attenuation (units) */
    uint8_t  aborting;         /* stolen / retriggered: partials ramping out */
    uint8_t  sc;               /* GM: SC-55-style voice */
    uint8_t  sc_group;         /* GM drums: exclusive group */
    uint8_t  sc_rev, sc_cho;   /* GM drums: per-note send scale (127 = full) */
    uint16_t meter;            /* per-block voice peak for UI level meters (written by owning core) */
} la_voice_t;

static la_partial_t     g_partial[LA_PARTIALS];
static uint8_t          g_partial_owner[LA_PARTIALS];   /* voice index or 0xFF */
static la_voice_t       g_voice[LA_PARTIALS];
static uint8_t          g_str_owner[LA_STR_RINGS];   /* partial slot + 1 using the ring, 0 = free */
static uint32_t         g_cap = LA_MT32_PARTIALS;    /* partial slots in use: 32 (MT-32), 64 (GM: hybrid notes take 2-4) */
static la_part_t        g_part[LA_PARTS];
static uint8_t          g_free_stack[LA_PARTIALS];   /* free partials: the last freed is reused first */
static uint32_t         g_free_n;
static int              g_stall = -1;            /* a voice being aborted for a stalled note-on; -2: waiting for shed slots */
static uint32_t         g_stall_free, g_stall_blocks;   /* ... the free slots it waits for, and for how long */
static uint32_t         g_blocks;                    /* render blocks so far (the steal score's clock) */
static uint32_t         g_gm_attack_probe_q8;        /* tools/gm_shortnote.py: every hybrid record's attack x this (0: the table) */
void la_set_gm_attack_scale(uint32_t q8) { g_gm_attack_probe_q8 = q8; }
static la_log_t         g_new_glide, g_new_glide_step;   /* GM portamento for the voice being started */
static la_log_t         g_new_detune;                    /* GM scale tuning for the voice being started */
/* GS drum key edits (NRPN 18/1A/1C/1D/1E rr) per drum map (use-for-rhythm 1 or 2);
 * 0xFF = the kit's own value; pitch in semitones */
typedef struct { int8_t pitch; uint8_t play, level, group, pan, rev, cho, rx; } la_drum_edit_t;
static la_drum_edit_t   g_drum_edit[2][128];
static void drum_map_reset(int m)
{
    for (int k = 0; k < 128; k++) {
        la_drum_edit_t *e = &g_drum_edit[m][k];
        e->pitch = 0; e->play = e->level = e->group = e->pan = e->rev = e->cho = e->rx = 0xFF;
    }
}
static void drum_edits_reset(void) { drum_map_reset(0); drum_map_reset(1); }

void la_internal_gs_drum(uint8_t map, uint8_t array, uint8_t key, uint8_t v)
{
    if (map > 1 || key > 127) return;
    la_drum_edit_t *e = &g_drum_edit[map][key];
    switch (array) {
    case 0: e->play = v; break;
    case 1: e->level = v; break;
    case 2: e->group = v; break;
    case 3: e->pan = v; break;
    case 4: e->rev = v; break;
    case 5: e->cho = v; break;
    case 6: e->rx = v; break;
    default: break;
    }
}
/* GM hybrid minimum gate (blocks): a note-off arriving earlier is held until then.
 * The SC-55's samples start at full level, so a zero-length note still sounds
 * its attack; the hybrid timbres' attacks ramp over the first milliseconds and
 * released at once they came out 5-30 dB quieter (docs/03-gs-gap-report.md 3.3) */
#ifndef LA_GM_MIN_GATE
#define LA_GM_MIN_GATE 20u
#endif
static uint32_t         g_gm_min_gate = LA_GM_MIN_GATE;
/* SC-55-style voices (reference side): envelopes run on a ~8 ms tick per voice (the
 * first about 1 ms after the note-on) and a note-off acts at the next one (8.4-9.2 ms
 * for a 0 ms note), cutting the attack: a note's length rounds up to that grid */
#define LA_SC_TICK 8u
static uint32_t         g_cost;                      /* GM: the sounding notes' CPU cost, cycles a sample */
static uint32_t         g_dec_cost;                  /* GM: ... and their coded waves' decoding, this block */
static uint32_t         g_mix_lvl;                   /* GM: the mix's level, sum |l| + |r| a block, held (shedding) */
static uint32_t         g_n_shed, g_n_steal;         /* GM: partials shed, notes stolen (la_gm_budget_stats) */
/* GM hybrid (proof of concept): programs played by an LA timbre instead of
 * the SC-55-style voice; per program a 246-byte timbre and a level offset */
static const uint8_t    *g_hyb_timbres, *g_hyb_on;
static const int16_t    *g_hyb_att;
static int               g_hyb_records = 128;           /* 256: records 128..255 for bank 127 */
#define LA_HYB_MT32_ATT  11                             /* bank 127 without a fitted record: median fitted offset */                /* voice being aborted: MIDI waits for it */
typedef struct { uint8_t m[3]; uint8_t len; } la_qev_t;
#define LA_MIDI_QUEUE 512
static la_qev_t         g_queue[LA_MIDI_QUEUE];
static uint32_t         g_q_head, g_q_n;
static uint32_t         g_age;
static int32_t          g_master_att;     /* master volume attenuation, units (linear law) */
static const la_bank_t *g_bank;
static la_midi_parser_t g_parser;
static uint8_t          g_chan_part[LA_CHANNELS];       /* channel -> part, 0xFF none */
static la_log_t         g_tune_log;                     /* master tune, octaves */
static char             g_display[LA_DISPLAY_LEN + 1];
static la_trace_cb      g_trace_cb;
static void            *g_trace_ctx;
static uint8_t          g_mode;
static uint8_t          g_mode_locked;
static uint8_t          g_part_lvl[LA_PARTS];
static la_reverb_t      g_reverb;
/* The modes' large buffers share memory: MT-32 reverb's delay lines, or GM's string rings,
 * instrument bodies and SC-55 effects RAM (96 KB vs 140 KB). Entering a mode clears its side
 * (fx_memory); the other side's parameters stay. */
static union {
    la_reverb_lines_t mt32;
    struct {
        int32_t   str_buf[LA_STR_RINGS][LA_STR_MAX / 2];   /* string partials' rings (GM hybrid), from a pool */
        la_body_t body[LA_BODY_TYPES];                    /* GM hybrid instrument bodies */
        uint16_t  sc_ram[LA_SC_FX_RAM];
    } gm;
} g_fx;
#define g_str_buf g_fx.gm.str_buf
#define g_body    g_fx.gm.body
/* Per-core mix accumulators for dual-core voice splitting (aligned so Core 0 and Core 1
 * do not share cache lines). Plain 32-bit integer sums: Core 0 + Core 1 is bit-exact. */
typedef struct {
    int32_t bus[2 * LA_BLOCK];
    int32_t bus_rd[2 * LA_BLOCK];
    int32_t rev[2 * LA_BLOCK];
    int32_t sc_rev[LA_BLOCK];
    int32_t sc_cho[LA_BLOCK];
    int32_t body_in[LA_BODY_TYPES][LA_BLOCK];
    int32_t solo[2 * LA_BLOCK];
} la_mix_acc_t;

static la_mix_acc_t     g_acc[3] __attribute__((aligned(32))); /* 0 & 2: Core 0 double-buffered; 1: Core 1 */
static uint8_t          g_acc_cur;                    /* active Core 0 accumulator index (0 or 2) */
static uint8_t          g_fx_pipe;                    /* opt-in 1-block FX pipeline for dual-core overlap */
static uint8_t          g_pipe_valid;                 /* 1: g_acc[g_acc_cur ^ 2] holds previous block awaiting FX */
static uint8_t          g_pipe_mode;                  /* mode of pending pipelined block */
static uint8_t          g_pipe_voices;                /* GM raw dither voice-active flag of pending block */
static uint16_t         g_pipe_solo;                  /* dbg_solo mask of pending pipelined block */
static la_dispatch_fn   g_worker_dispatch;
static la_wait_fn       g_worker_wait;
static void            *g_worker_ctx;
static uint8_t          g_c1_list[LA_PARTIALS];
static uint32_t         g_c1_n;
static uint8_t          g_analog_on = 1;
/* GM/GS (SC-55 style) */
static la_sc_fx_t       g_scfx;                       /* reverb + chorus (doc 4.0) */
static uint8_t          g_gm_master = 127;            /* GS master volume 0..127 (square law) */
static uint8_t          g_gm_raw;                     /* 1: no output boost / soft clip (calibration) */
static uint8_t          g_gm_kit_fallback;            /* 1: undefined kits play Standard */
static uint16_t         g_dbg_solo;                   /* debug: parts heard (bit per part; 0: all); voice management unchanged */
static uint16_t         g_gm_lfsr = 1;                /* output dither (16-bit LFSR, taps 0, 1, 7, 12) */
/* GM polyphony (M8, 2026-11-29, by listening): 40 partial slots (the CPU budget), the note to
 * steal chosen by a score. Experiments: a GM note cap (0: none), strings off */
#ifndef LA_GM_PARTIAL_CAP
#define LA_GM_PARTIAL_CAP 56u
#endif
#ifndef LA_GM_NOTE_CAP
#define LA_GM_NOTE_CAP    0
#endif
#ifndef LA_GM_SHED_RATIO
#define LA_GM_SHED_RATIO 0                            /* GM, over the budget or short of slots: voices this far below the mix (4: 12 dB) shed partials before notes are stolen; 0: off.
                                                         * Off since 2026-12-05: short of slots it shed held vocals (ABBA, Dancing Queen) */
#endif
#ifndef LA_GM_STEAL_SCORE
#define LA_GM_STEAL_SCORE 1                           /* 1: GM steals by a score (released, quiet, old; drums, bass kept); 0: the part's oldest */
#endif
/* GM CPU budget (cycles a sample on the FM-1 for the voices; 0: none; the fixed costs, effects and
 * output, about 35 % of a core, come on top): a note whose cost would take
 * the sounding notes past it makes room by the steal score, as a partial shortage does. Costs
 * fitted to the 128 programs on the emulated FM-1 (tools/fm1bench, 2026-11-29): per partial
 * LA synth 167, PCM 161, string 232, synth with formants 338, noise 65, SC-55 sampled 128;
 * per note hybrid 85, SC-55 113, overdrive +626, body send +89 */
#ifndef LA_QX_DEC_CYCLES                              /* coded waves on the FM-1 (LA_GM_CPU_BUDGET), fitted to the 12 benchmark */
#define LA_QX_DEC_CYCLES 155u                         /* windows against the uncompressed bank: cycles a decoded sample */
#endif
#ifndef LA_QX_READ_CYCLES
#define LA_QX_READ_CYCLES 15u                         /* ... and a reader's, an output sample (decoding or not) */
#endif
#ifndef LA_GM_CPU_BUDGET
#define LA_GM_CPU_BUDGET 16000u                       /* 2026-12-05, user: back off until no vocals drop (ABBA, Dancing Queen: 7 100 stole them in 32 % of
                                                       * the sounding 100 ms windows, 14 000 in 1 %); was 7 100 (worst 16 ms <= 161 % of a core) */
#endif
static uint32_t g_gm_cpu_budget = LA_GM_CPU_BUDGET;   /* runtime ceiling; preserved across la_init/la_reset_all */
static uint32_t g_gm_partial_limit;                   /* runtime GM partial ceiling (0 = full cap; reset on la_init) */
#ifndef LA_BENCH_NO_STRINGS
#define LA_BENCH_NO_STRINGS 0                         /* 1: string partials dropped, 2: played as plain LA synth partials */
#endif
#define LA_GM_VOICES      LA_GM_PARTIAL_CAP           /* all slots: hybrid notes take 2-4 (the SC-55 measured 25 voices, at 1-2 partials each) */
#define LA_GM_BOOST_Q8    320                         /* +1.94 dB listening boost into the knee soft clip: the loudest GM piece (LSL1, 46 min, raw peak 0.72 FS) is squeezed 1.9 dB at its single loudest sample, 0.2 dB at its top 0.01 %, 0.055 % of its samples past the knee (user 2026-11-27: "LSL1 should gently soft-clip as a worst case"; was +4.75 dB into u / (1 + |u|), which squeezed LSL1 7 dB at its peak and 3 dB on its top 1 %) */
#define LA_GM_OUT_GAIN_Q8 284                      /* +0.9 dB: SC-55-style voices reach the reference level (calibration/log.md) */
static int32_t          g_analog_hist[2][16];   /* analogue stage FIR history, a ring (g_analog_pos) */
static uint32_t         g_analog_pos;
static int32_t          g_dc_x[2], g_dc_y[2];

/* ---------------------------------------------------------------------- */

static uint8_t clamp_u8(uint32_t v, uint32_t hi) { return (uint8_t)(v > hi ? hi : v); }

static const uint8_t *resolve_timbre(uint8_t group, uint8_t num)
{
    switch (group & 3) {
    case 0:  return la_preset_timbres[num & 63];
    case 1:  return la_preset_timbres[64 + (num & 63)];
    case 2:  return g_timbre_mem + (num & 63) * LA_TIMBRE_SLOT;
    default: return la_rhythm_timbres[num < LA_RHYTHM_TIMBRES ? num : 0];
    }
}

void la_part_refresh_timbre(uint8_t part)
{
    if (part >= 8) return;
    const uint8_t *pt = g_patch_temp + part * LA_PATCH_TEMP_STRIDE;
    memcpy(g_timbre_temp + part * LA_TIMBRE_SLOT,
           resolve_timbre(pt[LA_PATCH_TIMBRE_GROUP], pt[LA_PATCH_TIMBRE_NUM]), LA_TIMBRE_RAW);
}

void la_part_program(uint8_t part, uint8_t program)
{
    if (part >= 8) return;
    memcpy(g_patch_temp + part * LA_PATCH_TEMP_STRIDE, g_patch_mem + (program & 127) * 8, 8);
    la_part_refresh_timbre(part);
}

char *la_internal_display(void) { return g_display; }
static int8_t edit_step(uint8_t v);
static void all_notes_off(uint8_t part, int force);
static uint8_t g_gm_rx[LA_PARTS];               /* GM: receive channel per part (GS 40 1x 02), 16 = off */
static void program_change_gm(uint8_t part, uint8_t prog);

void la_internal_gs_part(uint8_t part, uint8_t addr, uint8_t v)
{
    if (part >= LA_PARTS || g_mode != LA_MODE_GM) return;
    la_part_t *p = &g_part[part];
    uint8_t *pt = g_patch_temp + part * LA_PATCH_TEMP_STRIDE;
    switch (addr) {
    case 0x00: p->bank_msb = v; break;                                     /* tone number: bank */
    case 0x01: program_change_gm(part, v); break;                          /*   and program */
    case 0x02: g_gm_rx[part] = v > 16 ? 16 : v; la_system_changed(); break;
    case 0x13: all_notes_off(part, 0); p->mono = v == 0; break;
    case 0x15: la_internal_set_rhythm(part, v); break;
    case 0x16: { int32_t k = (int32_t)v - 64; p->key_shift = (int8_t)(k < -24 ? -24 : k > 24 ? 24 : k); break; }
    case 0x19: p->cc7 = v; pt[LA_PATCH_OUTPUT_LEVEL] = (uint8_t)(((uint32_t)v * 100u) / 127u); break;
    case 0x1A: p->vs_depth = v; break;
    case 0x1B: p->vs_offset = v; break;
    case 0x1C: p->cc10 = v ? v : 64; pt[LA_PATCH_PANPOT] = (uint8_t)(p->cc10 / 9u); break;   /* 0 = random: centre */
    case 0x1D: p->key_lo = v; break;
    case 0x1E: p->key_hi = v; break;
    case 0x21: p->cc93 = v; break;
    case 0x22: p->cc91 = v; p->rev_send = ((int32_t)v * 32767) / 127; break;
    case 0x30: p->edit.vib_rate = edit_step(v); break;
    case 0x31: p->edit.vib_depth = edit_step(v); break;
    case 0x32: p->edit.cutoff = edit_step(v); break;
    case 0x33: p->edit.resonance = edit_step(v); break;
    case 0x34: p->edit.attack = edit_step(v); break;
    case 0x35: p->edit.decay = edit_step(v); break;
    case 0x36: p->edit.release = edit_step(v); break;
    case 0x37: p->edit.vib_delay = edit_step(v); break;
    /* private codes (the bulk dump's fields without a single-parameter address on v1.21) */
    case LA_GS_PART_RXFLAGS: p->rx_nrpn = (v >> 7) & 1; break;
    case LA_GS_PART_MODE:                                                  /* b7 poly, b6-4 rhythm map */
        all_notes_off(part, 0); p->mono = !(v & 0x80);
        la_internal_set_rhythm(part, ((v >> 4) & 7) == 3 ? 1 : ((v >> 4) & 7) == 5 ? 2 : 0);
        break;
    case LA_GS_PART_MOD_PITCH: p->mod_dest = v; break;
    default:
        if (addr >= LA_GS_PART_SCALE && addr < LA_GS_PART_SCALE + 12) p->scale[addr - LA_GS_PART_SCALE] = (int8_t)((int32_t)v - 64);
        break;
    }
}

void la_internal_set_rhythm(uint8_t part, int on) { if (part < LA_PARTS) g_part[part].rhythm = (uint8_t)(on < 0 ? 0 : on > 2 ? 2 : on); }
const char *la_display_text(void) { g_display[LA_DISPLAY_LEN] = 0; return g_display; }

void la_set_trace(la_trace_cb cb, void *ctx) { g_trace_cb = cb; g_trace_ctx = ctx; }

void la_internal_trace(uint8_t kind, uint32_t addr, uint32_t len)
{
    if (!g_trace_cb) return;
    la_trace_t ev = { kind, addr, len };
    g_trace_cb(&ev, g_trace_ctx);
}

static void part_gm_defaults(la_part_t *p)
{
    p->bank_msb = p->bank_lsb = p->bank = 0;
    p->program = 0;
    p->rpn_msb = p->rpn_lsb = 0x7F;
    p->nrpn_msb = p->nrpn_lsb = 0x7F;
    p->param_nrpn = 0;
    p->tune_log = 0; p->fine_msb = 0x40; p->fine_lsb = 0; p->coarse = 0x40;
    p->key_shift = 0; p->mono = 0;
    p->porta = 0; p->porta_time = 0; p->last_key = 60; p->porta_ctl = 0xFF;
    p->rx_nrpn = 0;
    p->vs_depth = 64; p->vs_offset = 64;
    p->key_lo = 0; p->key_hi = 127;
    memset(p->scale, 0, sizeof p->scale);
    p->mod_dest = 10;
    memset(&p->edit, 0, sizeof p->edit);
    p->bend_range = 2;
    p->rev_send = (40 * 32767) / 127;            /* GM default reverb send */
    p->cc91 = 40; p->cc93 = 0;
    p->expr = 100;
    p->cc7 = 100; p->cc11 = 127; p->cc10 = 64; p->mod_raw = 0;
}

static void rebuild_free(void);

/* hand the shared buffers to the mode's effects (cleared) */
static void fx_memory(uint8_t mode)
{
    if (mode == LA_MODE_GM) {
        la_reverb_attach(&g_reverb, NULL);
        for (int k = 0; k < LA_BODY_TYPES; k++) la_body_reset(&g_body[k]);
        memset(g_str_buf, 0, sizeof g_str_buf);
        la_sc_fx_attach(&g_scfx, g_fx.gm.sc_ram);
    } else {
        la_sc_fx_attach(&g_scfx, NULL);
        la_reverb_attach(&g_reverb, &g_fx.mt32);
    }
}

void la_set_mode(uint8_t mode)
{
    uint8_t m = mode ? LA_MODE_GM : LA_MODE_MT32;
    if (m != g_mode) {
        /* the slot count differs between the modes: notes stop, as on a mode reset */
        la_qx_reset();
    la_strike_cache_reset();
        memset(g_partial, 0, sizeof g_partial);
        memset(g_voice, 0, sizeof g_voice);
        memset(g_partial_owner, 0xFF, sizeof g_partial_owner);
        memset(g_part_lvl, 0, sizeof g_part_lvl);
        for (uint32_t p = 0; p < LA_PARTS; p++) g_part[p].used = 0;
        g_mode = m;
        rebuild_free();
        g_stall = -1;
        g_pipe_valid = 0;
        g_acc_cur = 0;
        fx_memory(m);
    }
    g_mode = m;
    for (uint32_t p = 0; p < LA_PARTS; p++)
        g_part[p].rhythm = (uint8_t)(g_mode == LA_MODE_GM ? (p == 9) : (p == LA_RHYTHM_PART));
    la_system_changed();
}

uint8_t la_get_mode(void) { return g_mode; }
void la_set_mode_lock(int locked) { g_mode_locked = (uint8_t)(locked != 0); }
int  la_get_mode_lock(void) { return g_mode_locked; }

void la_system_changed(void)
{
    memset(g_chan_part, 0xFF, sizeof g_chan_part);
    for (uint32_t p = 0; p < LA_PARTS; p++) {
        if (g_mode == LA_MODE_GM) {
            uint8_t ch = g_gm_rx[p];
            g_part[p].channel = ch;
            if (ch < LA_CHANNELS && g_chan_part[ch] == 0xFF) g_chan_part[ch] = (uint8_t)p;
            g_part[p].reserve = p == 9 ? 6 : 2;          /* GS voice reserve */
            continue;
        }
        uint8_t ch = p < LA_MT32_PARTS ? g_system[LA_SYS_CHANNEL + p] : 16;
        g_part[p].channel = ch;
        if (ch < LA_CHANNELS && g_chan_part[ch] == 0xFF) g_chan_part[ch] = (uint8_t)p;
        g_part[p].reserve = p < LA_MT32_PARTS ? clamp_u8(g_system[LA_SYS_RESERVE + p], 32) : 0;
    }
    /* Master volume: its own linear-amplitude curve (spec 2.7). */
    g_master_att = la32_master_att[clamp_u8(g_system[LA_SYS_MASTER_VOLUME], 100)];
    la_reverb_set(&g_reverb, g_system[LA_SYS_REVERB_MODE], g_system[LA_SYS_REVERB_TIME], g_system[LA_SYS_REVERB_LEVEL]);
    /* Master tune 0..127 spans 432.1..457.6 Hz: 0.0827 octaves over 127 steps.
     * 64 = 440 Hz, measured against the reference (ADR-0003). CALIBRATE */
    g_tune_log = (la_log_t)((int64_t)((int32_t)clamp_u8(g_system[LA_SYS_MASTER_TUNE], 127) - 64) * 10925);
}

void la_set_bank(const la_bank_t *bank) { g_bank = bank; }
void la_set_worker(la_dispatch_fn dispatch, la_wait_fn wait, void *ctx)
{
    g_worker_dispatch = dispatch;
    g_worker_wait = wait;
    g_worker_ctx = ctx;
}
void la_set_fx_pipeline(int on)
{
    g_fx_pipe = (uint8_t)(on != 0);
    if (!g_fx_pipe) g_pipe_valid = 0;
}

/* Analogue output stage (spec 2.14): sample-and-hold plus reconstruction
 * filter, a treble lift peaking at +4.6 dB near 11.7 kHz; 9-tap minimum-phase
 * FIR (Q14), within 0.04 dB of the documented response below 12.5 kHz. */
static const int16_t g_analog_fir[9] = { 20827, -3533, -2593, 2922, -1808, 844, -350, 126, -104 };
void la_set_gm_output_raw(int raw) { g_gm_raw = (uint8_t)(raw != 0); }
void la_set_gm_hybrid_n(const uint8_t *timbres, const uint8_t *on, const int16_t *level_att, int records)
{
    g_hyb_timbres = timbres; g_hyb_on = on; g_hyb_att = level_att;
    g_hyb_records = records >= 256 ? 256 : 128;
}
void la_set_gm_hybrid(const uint8_t *timbres, const uint8_t *on, const int16_t *level_att)
{
    la_set_gm_hybrid_n(timbres, on, level_att, 128);
}
void la_set_gm_min_gate(uint32_t ms) { g_gm_min_gate = ms; }
void la_set_dbg_solo(uint16_t parts) { g_dbg_solo = parts; }
void la_set_gm_kit_fallback(int standard) { g_gm_kit_fallback = (uint8_t)(standard != 0); }
void la_set_gm_cpu_budget(uint32_t cycles) { g_gm_cpu_budget = cycles; }
uint32_t la_get_gm_cpu_budget(void) { return g_gm_cpu_budget; }
void la_set_gm_partial_limit(uint32_t limit)
{
    if (!limit || limit >= LA_GM_PARTIAL_CAP) g_gm_partial_limit = 0u;
    else g_gm_partial_limit = limit < 16u ? 16u : limit;
}
uint32_t la_get_gm_partial_limit(void) { return g_gm_partial_limit; }
void la_internal_gm_master(uint8_t v) { g_gm_master = v & 0x7F; }
void la_internal_gs_fx(uint8_t addr, uint8_t value) { la_sc_fx_param(&g_scfx, addr, value); }
void la_set_analog_output(int on) { g_analog_on = (uint8_t)(on != 0); memset(g_analog_hist, 0, sizeof g_analog_hist); }

static void parser_cb(const uint8_t *msg, size_t len, void *ctx)
{
    (void)ctx;
    la_midi_event(msg, len);
}

static void defaults(void)
{
    /* System: MT-32 power-on defaults. */
    memset(g_system, 0, sizeof g_system);
    g_system[LA_SYS_MASTER_TUNE] = 64;
    g_system[LA_SYS_REVERB_MODE] = 0;
    g_system[LA_SYS_REVERB_TIME] = 5;
    g_system[LA_SYS_REVERB_LEVEL] = 3;
    memcpy(g_system + LA_SYS_RESERVE, la_part_default_reserve, 9);
    for (uint32_t p = 0; p < LA_MT32_PARTS; p++) g_system[LA_SYS_CHANNEL + p] = (uint8_t)(p + 1);   /* ch 2..9, rhythm 10 */
    g_system[LA_SYS_MASTER_VOLUME] = 100;

    memset(g_timbre_mem, 0, sizeof g_timbre_mem);
    for (uint32_t i = 0; i < LA_MEM_TIMBRES; i++)
        la_timbre_default(g_timbre_mem + i * LA_TIMBRE_SLOT, "Memory", 0);

    for (uint32_t i = 0; i < LA_PATCHES; i++) {
        uint8_t *p = g_patch_mem + i * 8;
        p[LA_PATCH_TIMBRE_GROUP] = (uint8_t)(i >= 64);
        p[LA_PATCH_TIMBRE_NUM]   = (uint8_t)(i & 63);
        p[LA_PATCH_KEY_SHIFT]    = 24;
        p[LA_PATCH_FINE_TUNE]    = 50;
        p[LA_PATCH_BENDER_RANGE] = 12;
        p[LA_PATCH_ASSIGN_MODE]  = 0;
        p[LA_PATCH_REVERB]       = 1;
        p[7] = 0;
    }

    memset(g_patch_temp, 0, sizeof g_patch_temp);
    for (uint32_t p = 0; p < LA_PARTS; p++) {
        uint8_t *pt = g_patch_temp + p * LA_PATCH_TEMP_STRIDE;
        pt[LA_PATCH_OUTPUT_LEVEL] = 80;                 /* power-on default (ADR-0004) */
        pt[LA_PATCH_PANPOT] = p < LA_MT32_PARTS ? la_part_default_pan[p] : 7;
    }
    for (uint8_t p = 0; p < 8; p++) la_part_program(p, la_part_default_program[p]);

    memcpy(g_rhythm_setup, la_rhythm_setup_default, sizeof g_rhythm_setup);
}

/* all slots free (power-on order 0, 1, 2 ...), as many as the mode uses */
static void rebuild_free(void)
{
    g_cap = g_mode == LA_MODE_GM ? LA_GM_PARTIAL_CAP : LA_MT32_PARTIALS;
    g_cost = 0;
    g_dec_cost = 0;
    g_mix_lvl = 0;
    g_free_n = 0;
    for (int i = (int)g_cap - 1; i >= 0; i--) g_free_stack[g_free_n++] = (uint8_t)i;
    memset(g_str_owner, 0, sizeof g_str_owner);
}

void la_reset_all(void)
{
    la_qx_reset();
    la_strike_cache_reset();
    memset(g_partial, 0, sizeof g_partial);
    memset(g_voice, 0, sizeof g_voice);
    memset(g_partial_owner, 0xFF, sizeof g_partial_owner);
    memset(g_part_lvl, 0, sizeof g_part_lvl);
    memset(g_part, 0, sizeof g_part);
    drum_edits_reset();
    for (uint32_t p = 0; p < LA_PARTS; p++) g_gm_rx[p] = (uint8_t)p;
    for (uint32_t p = 0; p < LA_PARTS; p++) {
        part_gm_defaults(&g_part[p]);
        g_part[p].rhythm = (uint8_t)(g_mode == LA_MODE_GM ? (p == 9) : (p == LA_RHYTHM_PART));
    }
    rebuild_free();
    g_stall = -1;
    g_q_head = g_q_n = 0;
    g_age = 0;
    g_gm_master = 127;
    g_gm_lfsr = 1;
    la_sc_fx_init(&g_scfx);                           /* (clears its RAM in GM mode only) */
    if (g_mode == LA_MODE_GM)
        for (int k = 0; k < LA_BODY_TYPES; k++) la_body_reset(&g_body[k]);
    defaults();
    memset(g_display, ' ', MT32_DISPLAY_LEN);
    g_display[MT32_DISPLAY_LEN] = 0;
    la_system_changed();
}

static void voice_abort(la_voice_t *v);

/* GS reset / GM System On (reference side): sounding notes are cut with a fast
 * ramp, the parts, drum setups and receive channels return to their defaults with
 * NRPN received, the effects keep their tails unless their macros change */
void la_gs_reset(void)
{
    if (g_mode != LA_MODE_GM) {
        la_reset_all();
        la_set_mode(LA_MODE_GM);
    } else {
        for (uint32_t i = 0; i < LA_PARTIALS; i++)
            if (g_voice[i].active && !g_voice[i].aborting) voice_abort(&g_voice[i]);
        for (uint32_t p = 0; p < LA_PARTS; p++) {
            uint8_t used = g_part[p].used;
            memset(&g_part[p], 0, sizeof g_part[p]);
            part_gm_defaults(&g_part[p]);
            g_part[p].used = used;
            g_part[p].rhythm = (uint8_t)(p == 9);
            g_gm_rx[p] = (uint8_t)p;
        }
        drum_edits_reset();
        g_stall = -1;
        g_q_head = g_q_n = 0;
        g_gm_master = 127;
        la_sc_fx_reset(&g_scfx);
        la_system_changed();
    }
    for (uint32_t p = 0; p < LA_PARTS; p++) g_part[p].rx_nrpn = 1;
}

void la_init(void)
{
    la32_tables_init();
    la_midi_parser_init(&g_parser);
    g_trace_cb = NULL;
    g_worker_dispatch = NULL;
    g_worker_wait = NULL;
    g_worker_ctx = NULL;
    g_fx_pipe = 0;
    g_pipe_valid = 0;
    g_acc_cur = 0;
    g_gm_partial_limit = 0;
    g_mode = LA_MODE_MT32;
    g_mode_locked = 0;
    fx_memory(LA_MODE_MT32);
    la_reverb_init(&g_reverb);
    memset(g_acc, 0, sizeof g_acc);
    g_dc_x[0] = g_dc_x[1] = g_dc_y[0] = g_dc_y[1] = 0;
    memset(g_analog_hist, 0, sizeof g_analog_hist);
    la_out_set_latency(LA_LATENCY_PLAYBACK);
    la_out_reset();
    la_reset_all();
}

uint32_t la_active_partials(void)
{
    return g_cap - g_free_n;
}

uint32_t la_qx_readers(void) { return la_qx_readers_used(); }

void la_gm_budget_stats(uint32_t *shed, uint32_t *stolen) { *shed = g_n_shed; *stolen = g_n_steal; }

uint32_t la_part_partials(uint8_t part) { return part < LA_PARTS ? g_part[part].used : 0; }

void la_part_levels(uint8_t out[LA_PARTS])
{
    if (out) memcpy(out, g_part_lvl, LA_PARTS);
}

uint32_t la_active_voices(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < LA_PARTIALS; i++) n += g_voice[i].active;
    return n;
}

/* ---------------------------------------------------------------------- */
/* Allocation                                                              */

static void recount_usage(void)
{
    for (uint32_t p = 0; p < LA_PARTS; p++) g_part[p].used = 0;
    for (uint32_t i = 0; i < LA_PARTIALS; i++)
        if (g_partial_owner[i] != 0xFF) g_part[g_voice[g_partial_owner[i]].part].used++;
}

/* a voice's partial i back to the free slots */
static void partial_release(la_voice_t *v, int i)
{
    uint32_t idx = (uint32_t)(v->partial[i] - g_partial);
    g_free_stack[g_free_n++] = (uint8_t)idx;
    if (v->sc ? v->partial[i]->sc.qx_on : v->partial[i]->qx_on)       /* its coded-wave reader back to the pool */
        la_qx_rd_free(v->sc ? v->partial[i]->sc.qx : v->partial[i]->qx);
    for (uint32_t r = 0; r < LA_STR_RINGS; r++)
        if (g_str_owner[r] == idx + 1) g_str_owner[r] = 0;
    g_partial_owner[idx] = 0xFF;
    v->partial[i]->alive = 0;
    v->partial[i] = NULL;
}

static void voice_free(la_voice_t *v)
{
    for (int i = 0; i < 4; i++)
        if (v->partial[i]) partial_release(v, i);
    v->active = 0;
    v->held = 0;
    v->sustained = 0;
    g_cost -= v->cost < g_cost ? v->cost : g_cost;
    v->cost = 0;
    recount_usage();
}

static void voice_render_block(la_voice_t *v, la_mix_acc_t *acc, int32_t *bus, uint8_t worker);

static la_voice_t *find_free_voice(void)
{
    for (uint32_t i = 0; i < LA_PARTIALS; i++) if (!g_voice[i].active) return &g_voice[i];
    return NULL;
}

static uint32_t voice_partials(const la_voice_t *v)
{
    uint32_t n = 0;
    for (int k = 0; k < 4; k++) n += v->partial[k] != NULL;
    return n;
}

/* Abort (spec 2.10): every partial ramps down at the fastest rate and is
 * freed about 3.5 ms later; MIDI waits for it. */
static void voice_abort(la_voice_t *v)
{
    v->aborting = 1;
    v->held = 0;
    v->sustained = 0;
    for (int k = 0; k < 4; k++) if (v->partial[k]) la_partial_abort(v->partial[k]);
}

/* partials of the part's notes whose key is still down (or pedal-held) */
static uint32_t part_nonreleasing(uint8_t part)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < LA_PARTIALS; i++) {
        const la_voice_t *v = &g_voice[i];
        if (v->active && !v->aborting && v->part == part && (v->held || v->sustained)) n += voice_partials(v);
    }
    return n;
}

/* Victim within a part: oldest releasing note, then oldest pedal-held, then
 * oldest (first-priority modes: newest). */
static la_voice_t *part_victim(uint8_t part)
{
    const uint8_t *pt = g_patch_temp + part * LA_PATCH_TEMP_STRIDE;
    int newest = part != LA_RHYTHM_PART && (pt[LA_PATCH_ASSIGN_MODE] & 1);
    la_voice_t *best[3] = { NULL, NULL, NULL };
    for (uint32_t i = 0; i < LA_PARTIALS; i++) {
        la_voice_t *v = &g_voice[i];
        if (!v->active || v->aborting || v->part != part) continue;
        int cls = (!v->held && !v->sustained) ? 0 : (v->sustained ? 1 : 2);
        la_voice_t *b = best[cls];
        if (!b || (newest ? (int32_t)(v->age - b->age) > 0 : (int32_t)(v->age - b->age) < 0)) best[cls] = v;
    }
    return best[0] ? best[0] : best[1] ? best[1] : best[2];
}

static int part_over_reserve(uint8_t part) { return g_part[part].used > g_part[part].reserve; }

/* The 1st-gen stealing order (spec 2.10). req_res: 0 any, 1 string ring, 2 QOAX reader. NULL = drop. */
static la_voice_t *choose_victim(uint8_t part, uint32_t need, uint8_t req_res);
#ifndef LA_GM_STR_COST
#define LA_GM_STR_COST 261u                           /* a string partial (306 before its per-block trims) */
#endif
static uint32_t partial_cost(const la_partial_c *c)
{
    switch (c->type) {
    case LA_PT_OFF:    return 0;
    case LA_PT_PCM:    return 199;
    case LA_PT_STRING: return LA_GM_STR_COST;
    default:           return c->noise ? (c->vowel ? 108 : 47) : c->vowel ? 380 : 215;
    }
}
/* the budget would be passed with this much more */
static int gm_over_budget(uint32_t add)
{
    return g_gm_cpu_budget && g_mode == LA_MODE_GM && g_cost + g_dec_cost + add > g_gm_cpu_budget;
}
static int gm_over_partial_limit(uint32_t add_partials)
{
    if (g_mode != LA_MODE_GM || !g_gm_partial_limit || g_gm_partial_limit >= g_cap) return 0;
    return (g_cap - g_free_n) + add_partials > g_gm_partial_limit;
}

/* Under polyphony pressure, smoothly abort the 2nd unison string of a released or
 * pedal-sustained 2-string hybrid voice while the 1st string carries the tail. */
static void abort_unison_string(la_voice_t *v, uint32_t min_active)
{
    if (!v->hyb || g_cap - g_free_n < min_active) return;
    la_partial_t *p0 = v->partial[0], *p1 = v->partial[1];
    if (p0 && p1 && p0->alive && p1->alive && !p1->aborting &&
        !p0->is_sc && !p1->is_sc &&
        p0->c.type == LA_PT_STRING && p1->c.type == LA_PT_STRING) {
        la_partial_abort(p1);
    }
}

/* coded waves: every reader, and the decoding of those still decoding at their rates (source
 * samples an output sample, up to 32), recounted every block; a new note's coded partials at rate 1 */
static void dec_cost_update(void)
{
    uint32_t c = 0;
#if LA_QX_PLAYBACK
    for (uint32_t i = 0; i < LA_PARTIALS; i++) {
        const la_partial_t *pa = &g_partial[i];
        if (g_partial_owner[i] == 0xFF || !pa->alive) continue;
        const la_qx_rd_t *r = pa->is_sc ? (pa->sc.qx_on ? pa->sc.qx : NULL) : (pa->qx_on ? pa->qx : NULL);
        if (!r) continue;
        c += LA_QX_READ_CYCLES;
        if (!la_qx_rd_decoding(r)) continue;
        uint32_t inc = pa->is_sc ? pa->sc.inc : pa->pcm_inc;
        c += (LA_QX_DEC_CYCLES * (inc < (32u << 16) ? inc : 32u << 16)) >> 16;
    }
#endif
    g_dec_cost = c;
}

static int coded(const la_wave_t *w) { return w && w->codec == LA_CODEC_QOAX; }

/* ---- shedding: past the budget, a voice the mix masks (LA_GM_SHED_RATIO below it, settled:
 * released or 150 ms old) loses its weakest partial (a fade over two blocks), the rest raised to
 * keep its level (up to +6 dB); never its last partial, nor half of a ring-modulated pair ---- */

/* a partial's output this block: its level measured, and faded while it is shed */
static void shed_block(la_partial_t *pa, int32_t *x)
{
#if !LA_GM_SHED_RATIO
    (void)pa; (void)x;
    return;
#else
    uint32_t sum = 0;
    for (uint32_t i = 0; i < LA_BLOCK; i++) sum += (uint32_t)(x[i] < 0 ? -x[i] : x[i]);
    pa->lvl = (uint32_t)((int32_t)pa->lvl + (((int32_t)sum - (int32_t)pa->lvl) >> 2));
    if (!pa->shed) return;
    int32_t g = pa->shed_g;
    for (uint32_t i = 0; i < LA_BLOCK; i++) {
        x[i] = (int32_t)(((int64_t)x[i] * g) >> 15);
        g = g > 512 ? g - 512 : 0;                                 /* 64 samples */
    }
    pa->shed_g = (uint16_t)g;
    if (!g) pa->alive = 0;
#endif
}

/* a voice's partial k may be shed */
static int shed_ok(const la_voice_t *v, int k)
{
    const la_partial_t *pa = v->partial[k];
    if (!pa || !pa->alive || pa->shed || pa->aborting) return 0;
    if (!v->sc) {
        uint8_t m = v->pair_mode[k >> 1];
        if ((m == LA_PAIR_RING_P1 || m == LA_PAIR_RING) && v->partial[k ^ 1]) return 0;
    }
    return 1;
}

static int shed_one(la_voice_t *v)
{
    int n = 0, best = -1;
    uint32_t total = 0;
    for (int k = 0; k < 4; k++) {
        const la_partial_t *pa = v->partial[k];
        if (!pa || !pa->alive || pa->shed) continue;
        n++;
        total += pa->lvl;
        if (shed_ok(v, k) && (best < 0 || pa->lvl < v->partial[best]->lvl)) best = k;
    }
    if (n < 2 || best < 0) return 0;
    la_partial_t *pa = v->partial[best];
    pa->shed = 1;
    pa->shed_g = 32768;
    g_n_shed++;
    uint32_t rest = total - pa->lvl;
    int64_t c = rest ? ((int64_t)v->comp_tgt * total) / rest : 8192;
    v->comp_tgt = (int32_t)(c > 8192 ? 8192 : c);
    uint32_t pc = pa->is_sc ? 173u : partial_cost(&pa->c);
    pc = pc < v->cost ? pc : v->cost;
    v->cost = (uint16_t)(v->cost - pc);
    g_cost -= pc < g_cost ? pc : g_cost;
    return 1;
}

/* sheds until add more fits the budget: 1 when it does */
static int gm_shed(uint32_t add)
{
    if (!LA_GM_SHED_RATIO) return 0;
    while (gm_over_budget(add)) {
        la_voice_t *best = NULL;
        for (uint32_t i = 0; i < LA_PARTIALS; i++) {
            la_voice_t *v = &g_voice[i];
            if (!v->active || v->aborting || !(v->sc || v->hyb)) continue;
            if ((v->held || v->sustained) && g_blocks - v->t0 < 150) continue;      /* (a slow attack is not quiet) */
            if ((uint64_t)v->lvl * LA_GM_SHED_RATIO >= g_mix_lvl) continue;
            int n = 0, ok = 0;
            for (int k = 0; k < 4; k++) {
                if (v->partial[k] && v->partial[k]->alive && !v->partial[k]->shed) n++;
                ok |= shed_ok(v, k);
            }
            if (n < 2 || !ok) continue;
            if (!best || v->lvl < best->lvl) best = v;
        }
        if (!best || !shed_one(best)) return 0;
    }
    return 1;
}

/* short of slots: sheds partials of masked voices until slots for want free ones are fading
 * (only when there are enough to shed); 1 when it did (the note waits for them, g_stall -2) */
static int gm_shed_slots(uint32_t want)
{
    if (!LA_GM_SHED_RATIO || want <= g_free_n) return 0;
    uint32_t fading = 0, avail = 0;
    for (uint32_t i = 0; i < LA_PARTIALS; i++) {
        const la_voice_t *v = &g_voice[i];
        if (!v->active || v->aborting || !(v->sc || v->hyb)) continue;
        uint32_t n = 0, ok = 0;
        for (int k = 0; k < 4; k++) {
            const la_partial_t *pa = v->partial[k];
            if (pa && pa->shed && pa->alive) fading++;
            if (pa && pa->alive && !pa->shed) n++;
            ok += (uint32_t)shed_ok(v, k);
        }
        if ((v->held || v->sustained) && g_blocks - v->t0 < 150) continue;
        if ((uint64_t)v->lvl * LA_GM_SHED_RATIO >= g_mix_lvl || n < 2) continue;
        avail += ok < n - 1 ? ok : n - 1;
    }
    if (g_free_n + fading + avail < want) return 0;
    while (g_free_n + fading < want) {
        la_voice_t *best = NULL;
        for (uint32_t i = 0; i < LA_PARTIALS; i++) {
            la_voice_t *v = &g_voice[i];
            if (!v->active || v->aborting || !(v->sc || v->hyb)) continue;
            if ((v->held || v->sustained) && g_blocks - v->t0 < 150) continue;
            if ((uint64_t)v->lvl * LA_GM_SHED_RATIO >= g_mix_lvl) continue;
            int n = 0, ok = 0;
            for (int k = 0; k < 4; k++) {
                if (v->partial[k] && v->partial[k]->alive && !v->partial[k]->shed) n++;
                ok |= shed_ok(v, k);
            }
            if (n < 2 || !ok) continue;
            if (!best || v->lvl < best->lvl) best = v;
        }
        if (!best || !shed_one(best)) break;
        fading++;
    }
    g_stall = -2;
    g_stall_free = want;
    g_stall_blocks = 0;
    return 1;
}

/* shed partials whose fade has ended: their slots free */
static void shed_release(la_voice_t *v)
{
    int n = 0;
    for (int k = 0; k < 4; k++)
        if (v->partial[k] && v->partial[k]->shed && !v->partial[k]->alive) { partial_release(v, k); n++; }
    if (n) recount_usage();
}

/* the voice's gain toward its target after a shed (Q12), applied to its block gain */
static int32_t shed_comp(la_voice_t *v)
{
    int32_t d = v->comp_tgt - v->comp;
    v->comp += d > 1 || d < -1 ? d / 2 : d;
    return v->comp;
}

/* the GM note cap (experiment): at the cap, a note makes room as a partial shortage does */
static int gm_note_cap_full(void)
{
    if (!LA_GM_NOTE_CAP || g_mode != LA_MODE_GM) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < LA_PARTIALS; i++) n += g_voice[i].active && !g_voice[i].aborting;
    return (int)n >= (int)LA_GM_NOTE_CAP;
}

static uint32_t str_free_rings(void)
{
    uint32_t n = 0;
    for (uint32_t r = 0; r < LA_STR_RINGS; r++) n += !g_str_owner[r];
    return n;
}

static uint32_t qx_used_slots(void)
{
    if (!LA_QX_PLAYBACK || !g_bank || !g_bank->code) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < LA_PARTIALS; i++) {
        if (g_partial_owner[i] == 0xFF) continue;
        const la_partial_t *p = &g_partial[i];
        if (p->is_sc) {
            if (p->sc.qx_on || (p->sc.wave && p->sc.wave->codec == LA_CODEC_QOAX)) n++;
        } else {
            if (p->qx_on || (p->c.type == LA_PT_PCM && coded(p->c.wave))) n++;
        }
    }
    return n;
}

static int voice_has_res(const la_voice_t *v, uint8_t req_res)
{
    if (!req_res) return 1;
    for (int k = 0; k < 4; k++) {
        const la_partial_t *p = v->partial[k];
        if (!p) continue;
        if (req_res == 1) {
            if (!p->is_sc && p->str_buf) return 1;
        } else {
            if (p->is_sc ? (p->sc.qx_on || (p->sc.wave && p->sc.wave->codec == LA_CODEC_QOAX))
                         : (p->qx_on || (p->c.type == LA_PT_PCM && coded(p->c.wave)))) return 1;
        }
    }
    return 0;
}

static void count_part_voices(uint8_t part_voices[LA_PARTS])
{
    memset(part_voices, 0, LA_PARTS);
    for (uint32_t i = 0; i < LA_PARTIALS; i++) {
        const la_voice_t *v = &g_voice[i];
        if (v->active && !v->aborting && v->part < LA_PARTS)
            part_voices[v->part]++;
    }
}

static int gm_is_vocal_or_lead(uint8_t prog)
{
    prog &= 127u;
    /* Choir Aahs (52), Voice Oohs (53), Synth Voice (54), Lead 1-8 (80-87),
     * Pad 4 Choir (91), Pad 7 Halo (94). */
    return (prog >= 52u && prog <= 54u) || (prog >= 80u && prog <= 87u) ||
           prog == 91u || prog == 94u;
}

static int32_t gm_steal_score(const la_voice_t *v, const uint8_t *part_voices)
{
    int32_t att = 65535;                                   /* the loudest partial's attenuation, log units */
    int in_attack = 0;
    for (int k = 0; k < 4; k++) {
        const la_partial_t *pa = v->partial[k];
        if (!pa || !pa->alive) continue;
        int32_t a;
        if (pa->is_sc) {
            if (pa->sc.aenv.seg == 0) in_attack = 1;
            uint32_t lin = (uint32_t)(((int64_t)(pa->sc.aenv.value > 0 ? pa->sc.aenv.value : 0) >> 9) * pa->sc.static_gain_q15 >> 15);
            a = lin ? (int32_t)(-(la_log2_q30(lin << 15)) >> 12) : 65535;
        } else {
            if (pa->aenv.seg == 0) in_attack = 1;
            a = 65544 - (pa->amp >> 8);
        }
        if (a < att) att = a;
    }
    uint32_t age_ms = g_blocks - v->t0;
    /* Do not mistake a fresh note or slow-attack swell (choir/pad/strings) for silence. */
    if (age_ms < 20u || (v->held && in_attack && age_ms < 400u)) att = 0;
    /* Account for hybrid mix-stage gain offset (v->hyb_gain_q12 != 4096): e.g. boosted
     * pads/vocals like Pad 7 Halo (+14.7 dB) are much louder in the mix than raw pa->amp. */
    if (v->hyb && v->hyb_gain_q12 && v->hyb_gain_q12 != 4096u && att < 65535) {
        uint32_t g = v->hyb_gain_q12 > 65536u ? 65536u : v->hyb_gain_q12;
        int32_t g_att = (int32_t)((-(la_log2_q30(g << 14) + (4 << 24))) >> 12);
        att += g_att;
        if (att < 0) att = 0;
        if (att > 65535) att = 65535;
    }
    int32_t sc_db = att * 602 / 409600;                    /* 4096 units/octave = 6.02 dB -> integer dB */
    if (!v->held && !v->sustained) sc_db += 30;
    sc_db += age_ms >= 5000 ? 30 : (int32_t)(age_ms * 6 / 1000);
    if (g_part[v->part].rhythm) {
        sc_db -= 20;
    } else {
        uint8_t prog = g_part[v->part].program;
        if ((prog & 0x78) == 32) sc_db -= 10;              /* bass */
        else if (gm_is_vocal_or_lead(prog) && (v->held || v->sustained)) sc_db -= 15;
        if (part_voices) {
            uint8_t pv = part_voices[v->part];
            if ((v->held || v->sustained) && pv <= 1u) sc_db -= 20;   /* protect solo/last voice on a part */
            else if (pv > 2u) {
                int32_t extra = (int32_t)(pv - 2u) * 3;
                sc_db += extra > 12 ? 12 : extra;          /* busy chord parts shed first */
            }
        }
    }
    return sc_db;
}

int la_gm_trim_voice(void)
{
    if (g_mode != LA_MODE_GM) return 0;
    uint32_t lim = (g_gm_partial_limit && g_gm_partial_limit < g_cap) ? g_gm_partial_limit : g_cap;
    uint8_t part_voices[LA_PARTS];
    count_part_voices(part_voices);
    uint32_t live_p = 0;
    la_voice_t *best = NULL;
    int32_t best_s = INT32_MIN;
    for (uint32_t i = 0; i < LA_PARTIALS; i++) {
        la_voice_t *v = &g_voice[i];
        if (!v->active || v->aborting) continue;
        live_p += voice_partials(v);
        if (g_blocks - v->t0 < 40u) continue;              /* never cut a fresh note attack */
        int32_t s = gm_steal_score(v, part_voices);
        if (v->sustained && !v->held) s += 10;             /* pedal-held tails before actively held keys */
        if (s > best_s) { best_s = s; best = v; }
    }
    if (live_p <= lim || !best) return 0;
    g_n_steal++;
    voice_abort(best);
    return 1;
}

static la_voice_t *choose_victim(uint8_t part, uint32_t need, uint8_t req_res)
{
    if (g_mode == LA_MODE_GM && LA_GM_STEAL_SCORE) {
        /* the note whose loss is least heard, among the part's own and those of parts above their
         * reserve: score (dB) = its level below full + 30 if released + 6 a second of age (up to 30),
         * drums -20, bass -10, vocals/leads -15, solo part voice -20, busy chord parts +3/voice (up to +12);
         * notes under 20 ms or held in attack (< 400 ms) count as full level. When stealing for a shared pool
         * (string rings / QOAX readers), only voices holding that resource are eligible, falling back past
         * part reserves if needed. */
        (void)need;
        uint8_t part_voices[LA_PARTS];
        count_part_voices(part_voices);
        for (int pass = 0; pass < (req_res ? 2 : 1); pass++) {
            la_voice_t *best = NULL;
            int32_t best_s = INT32_MIN;
            for (uint32_t i = 0; i < LA_PARTIALS; i++) {
                la_voice_t *v = &g_voice[i];
                if (!v->active || v->aborting) continue;
                if (!voice_has_res(v, req_res)) continue;
                if (pass == 0 && v->part != part && !part_over_reserve(v->part)) continue;
                int32_t sc_db = gm_steal_score(v, part_voices);
                if (sc_db > best_s) { best_s = sc_db; best = v; }
            }
            if (best) return best;
        }
        return NULL;
    }
    if (g_mode == LA_MODE_GM) {
        /* SC-55 (measured): the part recycles its own oldest note; a part
         * without notes takes the oldest note of a part above its reserve */
        (void)need;
        la_voice_t *own = NULL, *other = NULL, *any = NULL;
        for (uint32_t i = 0; i < LA_PARTIALS; i++) {
            la_voice_t *v = &g_voice[i];
            if (!v->active || v->aborting || !voice_has_res(v, req_res)) continue;
            if (v->part == part) { if (!own || (int32_t)(v->age - own->age) < 0) own = v; }
            else if (part_over_reserve(v->part) && (!other || (int32_t)(v->age - other->age) < 0)) other = v;
            else if (req_res && (!any || (int32_t)(v->age - any->age) < 0)) any = v;
        }
        return own ? own : other ? other : any;
    }
    const uint8_t *pt = g_patch_temp + part * LA_PATCH_TEMP_STRIDE;
    int first_prio = part != LA_RHYTHM_PART && (pt[LA_PATCH_ASSIGN_MODE] & 1);
    uint32_t reserve = g_part[part].reserve;
    int rhythm = part == LA_RHYTHM_PART;
    la_voice_t *v;
    if (part_nonreleasing(part) + need > reserve) {
        if (first_prio) return NULL;
        if (need <= reserve) return part_victim(part);
        for (int q = LA_MT32_PARTS - 1; q >= 0; q--) {
            /* parts 8 -> 1 down to the requesting part, itself included: a part
             * over a zero reserve recycles its own releasing notes (SQ1 intro's
             * harp glissando, reserve 0: the reference keeps every note) */
            if (part_over_reserve((uint8_t)q) && (v = part_victim((uint8_t)q))) return v;
            if (!rhythm && q == part) break;
        }
        if (!rhythm && part_over_reserve(LA_RHYTHM_PART) && (v = part_victim(LA_RHYTHM_PART))) return v;
        return NULL;
    }
    for (int q = LA_MT32_PARTS - 1; q >= 0; q--)
        if (part_over_reserve((uint8_t)q) && (v = part_victim((uint8_t)q))) return v;
    if (part_over_reserve(LA_RHYTHM_PART) && (v = part_victim(LA_RHYTHM_PART))) return v;
    return part_victim(part);
}

/* ---------------------------------------------------------------------- */
/* Notes                                                                   */

/* Note-off: ENV MODE 1 (no sustain, all rhythm timbres) ignores it, except on
 * internal key 0 (key0 = 1); those partials run T1..T4 and release on their
 * own. All Notes Off passes key0 = 0: it skips them even on key 0. */
/* the block at which a pending note-off is acted on */
static uint32_t voice_gate(const la_voice_t *v)
{
    if (v->hyb) return g_gm_min_gate;
    uint32_t age = g_blocks - v->t0;
    return ((age + LA_SC_TICK - 1u) / LA_SC_TICK) * LA_SC_TICK + 1u;
}

static void voice_release(la_voice_t *v, int key0)
{
    for (int i = 0; i < 4; i++) {
        la_partial_t *p = v->partial[i];
        if (!p) continue;
        if (p->is_sc) { if (p->sc.note_off_ok) la_sc_release(&p->sc); }
        else if (!p->c.no_sustain || (key0 && v->ikey == 0)) la_partial_release(p);
    }
    abort_unison_string(v, 16u);
}

/* Volume terms of A_base (spec 2.7): master + part volume + expression, units. */
static int32_t part_vol_att(uint8_t part)
{
    const uint8_t *pt = g_patch_temp + part * LA_PATCH_TEMP_STRIDE;
    const la_part_t *p = &g_part[part];
    return g_master_att + la32_level_att[clamp_u8(pt[LA_PATCH_OUTPUT_LEVEL], 100)]
                        + la32_level_att[p->expr > 100 ? 100 : p->expr];
}

static const sc_kit_t *sc_resolve_kit(uint8_t prog)
{
    for (uint32_t k = 0; k < SC_KITS; k++) if (sc_kits[k].pc == prog) return &sc_kits[k];
    for (uint32_t k = 0; k < SC_KITS; k++) if (sc_kits[k].pc == (prog & 0x78)) return &sc_kits[k];
    return g_gm_kit_fallback ? &sc_kits[0] : NULL;
}

/* GM/GS: SC-55-style tones (ADR-0006). Returns 1 when MIDI must stall. */
static int sc_note_on(uint8_t part, uint8_t note, uint8_t vel, const uint8_t *hraw, const gs_hyb_entry_t *gs_layer)
{
    la_part_t *pp = &g_part[part];
    const sc_tone_t *tone;
    uint8_t key = note, level = 127, flags = 0x11, group = 0, rev = 127, cho = 127, pmask = 3;
    int8_t dpan = 0;
    int drum = pp->rhythm;
    if (drum) {
        /* kit(pc), else kit(pc & ~7), else silent (or Standard, by option) */
        const sc_kit_t *kit = sc_resolve_kit(pp->program);
        if (!kit) return 0;
        uint16_t t = kit->tone[note & 127];
        if (t >= SC_TONES) return 0;
        if (!(kit->flags[note] & 0x10)) return 0;
        tone = &sc_tones[t];
        key = kit->key[note]; level = kit->level[note]; flags = kit->flags[note]; group = kit->group[note];
        dpan = (int8_t)((int32_t)kit->pan[note] - 64); rev = kit->rev[note]; cho = kit->cho[note];
        {   /* GS drum key edits (NRPN) */
            const la_drum_edit_t *de = &g_drum_edit[(pp->rhythm == 2) ? 1 : 0][note & 127];
            if (de->rx != 0xFF && !(de->rx & 0x10)) return 0;            /* note-on not received */
            if (de->play != 0xFF) key = de->play;
            if (de->group != 0xFF) group = de->group;
            if (de->rx != 0xFF) flags = (uint8_t)((flags & ~1u) | (de->rx & 1u));   /* note-off received */
            int32_t k = (int32_t)key + de->pitch;
            key = (uint8_t)(k < 0 ? 0 : k > 127 ? 127 : k);
            if (de->level != 0xFF) level = de->level;
            if (de->pan != 0xFF) {
                static uint32_t rnd = 0x9E3779B9u;          /* pan 0: random per note */
                rnd = rnd * 1664525u + 1013904223u;
                dpan = (int8_t)(de->pan ? (int32_t)de->pan - 64 : (int32_t)(rnd >> 25) - 64);
            }
            if (de->rev != 0xFF) rev = de->rev;
            if (de->cho != 0xFF) cho = de->cho;
        }
        /* exclusive group: cut sounding notes of the same group on this part */
        if (group)
            for (uint32_t i = 0; i < LA_PARTIALS; i++) {
                la_voice_t *o = &g_voice[i];
                if (o->active && (o->sc || o->hyb) && o->part == part && o->sc_group == group && !o->aborting) {
                    for (int k = 0; k < 4; k++) if (o->partial[k]) la_partial_abort(o->partial[k]);
                    o->aborting = 1;
                }
            }
    } else if (gs_layer) {
        uint16_t t = la_sc_tone_for(gs_layer->layer_bank, gs_layer->layer_prog);
        if (t >= SC_TONES) return 0;
        tone = &sc_tones[t];
        pmask = gs_layer->layer_pmask;
    } else {
        /* a layer record may sit on another program's sampled voice (Crystal on the Marimba's) */
        uint8_t tp = pp->program;
        if (hraw && la_gm_layer_prog[tp & 127] != 0xFF) tp = la_gm_layer_prog[tp & 127];
        uint16_t t = la_sc_tone_for(pp->bank, tp);
        if (t >= SC_TONES) return 0;
        tone = &sc_tones[t];
    }
    uint8_t pused = tone->partials_used & pmask;
    uint32_t need = (uint32_t)((pused & 1) + ((pused >> 1) & 1));
    if (!need) return 0;
    uint32_t cost = 102 + 173 * need;                              /* (LA_GM_CPU_BUDGET) */
    uint32_t dcost = g_bank && g_bank->code ? (LA_QX_DEC_CYCLES + LA_QX_READ_CYCLES) * need : 0;   /* (the device bank: every sample coded) */
    uint32_t qx_need = (LA_QX_PLAYBACK && g_bank && g_bank->code) ? need : 0;
    int short_qx = qx_need && (qx_used_slots() + qx_need > LA_QX_READERS);
    int short_p = g_free_n < need + (g_cap - LA_GM_VOICES) || short_qx || gm_note_cap_full();
    if (short_p && !short_qx && !gm_note_cap_full() && gm_shed_slots(need + (g_cap - LA_GM_VOICES))) return 1;   /* (waits for the fades) */
    int over = !hraw && (gm_over_budget(cost + dcost) || gm_over_partial_limit(need)); /* (a layer: its note checked both) */
    if (over && !short_p && gm_shed(cost + dcost)) over = 0;      /* (masked voices lighter first) */
    if (short_p || over) {
        la_voice_t *victim = choose_victim(part, need, short_qx ? 2 : 0);
        if (victim) {
            g_n_steal++;
            voice_abort(victim);
            g_stall = (int)(victim - g_voice);
            return 1;
        }
        if (short_p) return 0;
    }
    la_voice_t *v = find_free_voice();
    if (!v) return 0;
    memset(v, 0, sizeof *v);
    v->active = 1; v->held = 1; v->note = note; v->part = part; v->age = g_age++; v->t0 = g_blocks; v->glide = g_new_glide; v->glide_step = g_new_glide_step; v->detune = g_new_detune;
    v->cost = (uint16_t)cost;
    g_cost += cost;
    g_dec_cost += dcost;                                           /* (until the next block's recount) */
    v->sc = 1; v->sc_group = group; v->sc_rev = rev; v->sc_cho = cho;
    v->comp = v->comp_tgt = 4096;
    v->drum_level = gs_layer ? gs_layer->layer_level : (drum ? level : 127);   /* (stage 1 with the part volume) */
    int k = 0;
    for (int pi = 0; pi < 2; pi++) {
        if (!(pused & (1u << pi))) continue;
        la_partial_t *pa = &g_partial[g_free_stack[--g_free_n]];
        memset(pa, 0, sizeof *pa);
        pa->is_sc = 1;
        pa->alive = (uint8_t)la_sc_start(&pa->sc, tone, pi, key, vel, g_bank, drum, 127, dpan, flags, drum ? NULL : &pp->edit);
        if (gs_layer && pmask != 3) pa->sc.pan = 0;
        if (hraw) la_darken_setup(&pa->dk, hraw[LA_TC_STRUCT12] >> 4, hraw[LA_TC_STRUCT34] >> 4, (int32_t)note);   /* a layer record's darkening */
        v->partial[k] = pa;
        g_partial_owner[pa - g_partial] = (uint8_t)(v - g_voice);
        k++;
    }
    recount_usage();
    return 0;
}

/* Returns 1 when a voice had to be aborted first: the caller re-queues the
 * note-on and MIDI waits until the abort has finished (spec 2.10). */
static void note_off(uint8_t part, uint8_t note);

/* the partials a layered note's sampled layer takes (sc_note_on's non-drum tone) */
static uint32_t sc_layer_need(uint8_t part, const gs_hyb_entry_t *gs_layer)
{
    const la_part_t *pp = &g_part[part];
    uint16_t t;
    uint8_t pmask = 3;
    if (gs_layer) {
        t = la_sc_tone_for(gs_layer->layer_bank, gs_layer->layer_prog);
        pmask = gs_layer->layer_pmask;
    } else {
        uint8_t tp = pp->program;
        if (la_gm_layer_prog[tp & 127] != 0xFF) tp = la_gm_layer_prog[tp & 127];
        t = la_sc_tone_for(pp->bank, tp);
    }
    if (t >= SC_TONES) return 0;
    uint8_t pu = sc_tones[t].partials_used & pmask;
    return (pu & 1u) + ((pu >> 1) & 1u);
}

/* hybrid record's level correction at this key (tools/gm_keylevel.py), interpolated */
static int32_t gm_keylevel_att(uint32_t rec, uint8_t note)
{
    if (rec > 255) return 0;
    const int8_t *t = gm_keylevel[rec];
    if (note <= 24) return t[0];
    if (note >= 108) return t[GM_KEYLEVEL_POINTS - 1];
    uint32_t i = (uint32_t)(note - 24) / 6, f = (uint32_t)(note - 24) % 6;
    return ((int32_t)t[i] * (int32_t)(6 - f) + (int32_t)t[i + 1] * (int32_t)f) / 6;
}

/* GS tone edits for a hybrid timbre: the SC-55 tone's own parameters moved as
 * on the reference (la_sc.c, measured steps), expressed as time ratios, a
 * cutoff shift and vibrato changes */
static int hyb_edit(const la_part_t *pp, uint32_t rec, uint8_t note, la_hyb_edit_t *x)
{
    const la_sc_edit_t *e = &pp->edit;
    uint16_t t = la_sc_tone_for((rec >= 128 && rec < 256) ? 127 : pp->bank, (uint8_t)(rec & 127));
    if (t >= SC_TONES) t = la_sc_tone_for(0, (uint8_t)(rec & 127));
    if (t >= SC_TONES) return 0;
    const sc_tone_t *tone = &sc_tones[t];
    const sc_partial_t *p0 = &tone->p[(tone->partials_used & 1) ? 0 : 1];
    /* the SC-55's attack changes across the keyboard (its samples, its time
     * keyfollow); the hybrid attacks were fitted at C4, so they follow the tone's
     * attack from there (Piccolo: 114 ms at C4, 17 ms at C7 on the reference) */
    uint32_t akf = 65536u;
    {
        uint32_t a0 = la_sc_attack_us(tone, 60), a1 = la_sc_attack_us(tone, note);
        if (a0 >= 2000u && note != 60) {
            uint64_t q = ((uint64_t)a1 << 16) / a0;
            akf = (uint32_t)(q < 4096u ? 4096u : q > (16u << 16) ? (16u << 16) : q);   /* x1/16 .. x16 */
        }
    }
    {   /* per record: the attack fitted on short notes (tools/gm_shortnote.py) */
        uint32_t q = g_gm_attack_probe_q8 ? g_gm_attack_probe_q8 : (rec < 256 && gm_attack_q8[rec] ? gm_attack_q8[rec] : 256u);
        if (q != 256u) akf = (akf >> 8) * q + (((akf & 255u) * q) >> 8);
    }
    if (!e->attack && !e->decay && !e->release && !e->cutoff && !e->vib_depth && !e->vib_rate && akf == 65536u) return 0;
    /* the segments each edit moves on the SC-55 (attack T1-T2, decay T3-T4), the
     * ratio taken on the longer of the two (a short segment says little) */
    uint8_t aseg = (uint8_t)(p0->tva_T1 & 127), dseg = (uint8_t)(p0->tva_T3 & 127);
    if (sc_env_time_ms[p0->tva_T2 & 127] > sc_env_time_ms[aseg]) aseg = (uint8_t)(p0->tva_T2 & 127);
    if (sc_env_time_ms[p0->tva_T4 & 127] > sc_env_time_ms[dseg]) dseg = (uint8_t)(p0->tva_T4 & 127);
    const uint8_t idx[3] = { aseg, dseg, (uint8_t)(p0->tva_T5 & 127) };
    const int8_t d[3] = { e->attack, e->decay, e->release };
    uint16_t q8[3], add[3];
    for (int i = 0; i < 3; i++) {
        int32_t n = (int32_t)idx[i] + 2 * d[i];
        n = n < 0 ? 0 : n > 127 ? 127 : n;
        uint32_t t0 = sc_env_time_ms[idx[i]], t1 = sc_env_time_ms[n];
        if (t0) { uint32_t q = (t1 * 256u + t0 / 2) / t0; q8[i] = (uint16_t)(q > 65535 ? 65535 : q < 16 ? 16 : q); add[i] = 0; }
        else { q8[i] = 256; add[i] = (uint16_t)(t1 > 65535 ? 65535 : t1); }
    }
    {
        uint32_t q = (uint32_t)(((uint64_t)q8[0] * akf + 32768) >> 16);
        x->att_q8 = (uint16_t)(q < 16 ? 16 : q > 65535 ? 65535 : q);
    }
    x->dec_q8 = q8[1]; x->rel_q8 = q8[2];
    x->att_add = add[0]; x->dec_add = add[1]; x->rel_add = add[2];
    /* cutoff: 0.6 LA steps per edit step, measured on Strings (an SC-55 index step
     * is about 1.03 semitones, an LA step 0.75, but the SC-55's cutoff sits above
     * most of its samples' content: the first steps down change little) */
    x->cut_steps = (int8_t)(e->cutoff < 0 ? (e->cutoff * 60 - 50) / 100 : 0);
    {
        int32_t i0 = p0->pitch_lfo1_depth & 127, i1 = i0 + 2 * e->vib_depth;
        i1 = i1 < 0 ? 0 : i1 > 127 ? 127 : i1;
        int32_t dc = (int32_t)sc_pitch_lfo_decicents[i1] - (int32_t)sc_pitch_lfo_decicents[i0];   /* deci-cents */
        x->vdepth_add = (la_log_t)(((int64_t)dc << 24) / 12000);
    }
    {
        int32_t i0 = tone->lfo1_rate & 127, i1 = i0 + e->vib_rate;
        i1 = i1 < 0 ? 0 : i1 > 127 ? 127 : i1;
        uint32_t h0 = sc_lfo_rate_centihz[i0], h1 = sc_lfo_rate_centihz[i1];
        x->vrate_q8 = h0 ? (h1 * 256u + h0 / 2) / h0 : 256u;
    }
    return 1;
}

/* GM portamento rate per CC5 value, octaves (Q24) per 1 ms block: a linear glide at a
 * constant rate (reference side: CC5 20 / 40 / 64 / 96 = 120 / 50 / 19 / 4.6 semitones a
 * second; log2 interpolated, the end slopes extended) */
static const uint32_t g_porta_step[128] = { 402653,385408,368901,353101,337978,323503,309648,296386,283692,271541,259912,248780,238125,227926,218164,208820,199877,191316,183122,175279,167772,160587,153709,147126,140824,134793,129020,123494,118205,113142,108296,103658,99219,94969,90902,87008,83282,79715,76301,73033,69905,67143,64490,61941,59494,57143,54885,52716,50633,48633,46711,44865,43092,41390,39754,38183,36675,35225,33833,32497,31212,29979,28795,27657,26564,25412,24310,23256,22248,21283,20361,19478,18633,17826,17053,16313,15606,14929,14282,13663,13071,12504,11962,11443,10947,10472,10018,9584,9168,8771,8391,8027,7679,7346,7027,6723,6431,6152,5886,5630,5386,5153,4929,4716,4511,4316,4129,3950,3778,3614,3458,3308,3164,3027,2896,2770,2650,2535,2425,2320,2220,2123,2031,1943,1859,1778,1701,1628 };

/* GM part gain, Q15 (reference side): the voice's first level stage is
 * L = 16384 x (CC7 x CC11 x master x drum level / 127^4)^2 - 2 (truncated, >= 0),
 * written to the chip as t = L >> 7 (level t x 128) unless L mod 128 is 0..7 or
 * 127 (then L exactly); gain = level / 16384. CC7 12..15 sit at -42.1 dB,
 * 4..11 are silent, 3 and 2 come back at about -67 / -62 dB */
static int32_t gm_part_gain_target(const la_part_t *p, uint8_t drum_level);

/* reference side: a CC7 / CC11 / master volume / drum level change on a sounding
 * note glides, a one-pole in the linear gain domain with tau about 2 ms (50 % in
 * 1.4 ms, 99 % in 10), up and down alike; per 1 ms block, its mean over the block */
static int32_t gm_part_gain(la_voice_t *v, const la_part_t *p, uint8_t drum_level)
{
    int32_t t = gm_part_gain_target(p, drum_level);
    if (!v->pg_set) { v->pg = t; v->pg_set = 1; return t; }
    int32_t d = t - v->pg;
    if (!d) return t;
    int32_t prev = v->pg;
    v->pg = t - (int32_t)(((int64_t)d * 19874) >> 15);         /* e^(-1 ms / 2 ms) left */
    if (v->pg == prev) v->pg = t;
    return (int32_t)(((int64_t)prev + v->pg) / 2);
}

static int32_t gm_part_gain_target(const la_part_t *p, uint8_t drum_level)
{
    int64_t g = ((int64_t)p->cc7 * p->cc11 * g_gm_master) << 16;          /* Q16 fraction of 127^3 */
    g /= 2048383;                                                          /* 127^3 */
    g = (g * drum_level) / 127;
    int64_t l = ((g * g) >> 18) - 2;                                       /* 16384 x g^2 (g Q16) */
    if (l <= 0) return 0;
    uint32_t m = (uint32_t)l & 127u;
    if (!(m <= 7 || m == 127)) l = (l >> 7) << 7;
    return (int32_t)(l * 2);                                               /* Q14 -> Q15 */
}

/* GM hybrid: the reference floors tone x partial x velocity level at about
 * -45.5 dB of full scale (measured on four tones); the hybrid's velocity
 * stops at the velocity that reaches that floor for the program's SC-55 tone */
static uint8_t g_gm_velfloor_on = 1;
void la_set_gm_vel_floor(int on) { g_gm_velfloor_on = (uint8_t)(on != 0); }

/* GM hybrid: the reference stops a note's level at an 8-bit floor; the hybrid
 * voices reach that level at their own velocity (measured per record) */
static uint8_t hyb_vel_floor(const la_part_t *pp, uint32_t rec, uint8_t vel)
{
    (void)pp;
    uint8_t f = g_gm_velfloor_on && rec < 256 ? gm_velfloor[rec] : 0;
    return vel < f ? f : vel;
}

static const gs_hyb_entry_t *gs_hyb_find(uint8_t bank, uint8_t prog)
{
    for (uint32_t i = 0; i < gs_hyb_entry_count; i++)
        if (gs_hyb_entries[i].bank == bank && gs_hyb_entries[i].prog == prog)
            return &gs_hyb_entries[i];
    return NULL;
}

/* Drum-kit SFX keys (Orchestra/SFX/CM-64) that reference an SC-55 SFX tone (prog 120..127)
 * with a synthesized GM/GS replacement route through that hybrid voice rather than raw PCM. */
static int drum_sfx_hyb_find(uint16_t ti, const gs_hyb_entry_t **gs_out, uint8_t *b0_out)
{
    if (ti >= 200) return 0;
    for (uint32_t i = 0; i < gs_hyb_entry_count; i++) {
        const gs_hyb_entry_t *e = &gs_hyb_entries[i];
        if (e->prog >= 120 && la_sc_tone_for(e->bank, e->prog) == ti) {
            *gs_out = e;
            return 1;
        }
    }
    for (uint8_t p = 120; p < 128; p++) {
        if (g_hyb_on[p] && la_sc_tone_for(0, p) == ti) {
            *gs_out = NULL;
            *b0_out = p;
            return 1;
        }
    }
    return 0;
}

static int note_on(uint8_t part, uint8_t note, uint8_t vel)
{
    int layered = 0;                                               /* GM: a sampled layer under the hybrid timbre */
    const gs_hyb_entry_t *gs_layer = NULL;
    const uint8_t *raw;
    const uint8_t *pt = g_patch_temp + part * LA_PATCH_TEMP_STRIDE;
    la_note_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    uint8_t pan = 7;
    int32_t key_att = 0;
    int32_t knote = note;
    int32_t key_shift = 0;

    uint8_t rev_on = 1;
    uint8_t ikey = note;                           /* v1.07: melodic internal key = MIDI key (key shift acts on pitch) */
    uint8_t hyb = 0, hyb_pcm_tvf = 0, hyb_strings = 0, hyb_drive = 0, gs_vowel = 0;
    uint8_t drum_hyb = 0, drum_level = 127, drum_rev = 127, drum_cho = 127, drum_group = 0;
    uint32_t hyb_rec = 0;                          /* hybrid record (128.. : bank 127) */
    if (g_mode == LA_MODE_GM) {
        uint32_t prog = g_part[part].program & 127;
        if (!g_hyb_on) return sc_note_on(part, note, vel, NULL, NULL);
        if (g_part[part].rhythm) {
            const sc_kit_t *kit = sc_resolve_kit(g_part[part].program);
            if (!kit) return 0;
            uint16_t ti = kit->tone[note & 127];
            const gs_hyb_entry_t *gs = NULL;
            uint8_t b0_prog = 0;
            if (ti >= SC_TONES || !(kit->flags[note] & 0x10)) return 0;
            if (!drum_sfx_hyb_find(ti, &gs, &b0_prog)) return sc_note_on(part, note, vel, NULL, NULL);
            uint8_t key = kit->key[note], level = kit->level[note], group = kit->group[note];
            uint8_t rev = kit->rev[note], cho = kit->cho[note];
            int32_t dpan_raw = kit->pan[note];
            const la_drum_edit_t *de = &g_drum_edit[(g_part[part].rhythm == 2) ? 1 : 0][note & 127];
            if (de->rx != 0xFF && !(de->rx & 0x10)) return 0;
            if (de->play != 0xFF) key = de->play;
            if (de->group != 0xFF) group = de->group;
            int32_t k_ = (int32_t)key + de->pitch;
            key = (uint8_t)(k_ < 0 ? 0 : k_ > 127 ? 127 : k_);
            if (de->level != 0xFF) level = de->level;
            if (de->pan != 0xFF) dpan_raw = de->pan ? de->pan : 64;
            if (de->rev != 0xFF) rev = de->rev;
            if (de->cho != 0xFF) cho = de->cho;
            if (group)
                for (uint32_t i = 0; i < LA_PARTIALS; i++) {
                    la_voice_t *o = &g_voice[i];
                    if (o->active && (o->sc || o->hyb) && o->part == part && o->sc_group == group && !o->aborting) {
                        for (int k = 0; k < 4; k++) if (o->partial[k]) la_partial_abort(o->partial[k]);
                        o->aborting = 1;
                    }
                }
            drum_hyb = 1;
            knote = key;
            drum_level = level;
            drum_rev = rev;
            drum_cho = cho;
            drum_group = group;
            pan = (uint8_t)((dpan_raw * 14 + 63) / 127);
            hyb = 1;
            if (gs) {
                hyb_pcm_tvf = (gs->flags >> 1) & 1;
                hyb_strings = (gs->flags >> 2) & 15;
                hyb_drive   = (gs->flags >> 6) & 3;
                raw = gs->timbre;
                hyb_rec = 256u | gs->prog;
                key_att = gs->att;
                gs_vowel = gs->vowel;
                if (gs->layer_bank != 0xFF) { layered = 1; gs_layer = gs; }
            } else {
                hyb_pcm_tvf = (g_hyb_on[b0_prog] >> 1) & 1;
                hyb_strings = (g_hyb_on[b0_prog] >> 2) & 15;
                hyb_drive   = (g_hyb_on[b0_prog] >> 6) & 3;
                raw = g_hyb_timbres + (size_t)b0_prog * LA_TIMBRE_RAW;
                hyb_rec = b0_prog;
                key_att = (g_hyb_att ? g_hyb_att[b0_prog] : 0) + gm_keylevel_att(b0_prog, (uint8_t)knote);
                layered = (raw[LA_TC_ENVMODE] & 8) != 0;
            }
        } else if (g_part[part].bank == 127) {
            /* GS bank 127 is the MT-32 map: the MT-32 timbre itself (fitted when the table has it) */
            if (g_hyb_records == 256) {
                if (!g_hyb_on[128 + prog]) return sc_note_on(part, note, vel, NULL, NULL);   /* fitted table: off = sampled */
                prog += 128;
            } else {
                hyb = 1;
                raw = la_preset_timbres[prog];
                key_att = LA_HYB_MT32_ATT;
                hyb_rec = 128 + prog;
            }
        } else if (g_part[part].bank && la_sc_tone_for(g_part[part].bank, (uint8_t)prog) != la_sc_tone_for(0, (uint8_t)prog)) {
            const gs_hyb_entry_t *gs = gs_hyb_find(g_part[part].bank, (uint8_t)prog);
            if (!gs) return sc_note_on(part, note, vel, NULL, NULL);
            hyb = 1;
            hyb_pcm_tvf = (gs->flags >> 1) & 1;
            hyb_strings = (gs->flags >> 2) & 15;
            hyb_drive   = (gs->flags >> 6) & 3;
            raw = gs->timbre;
            hyb_rec = 256u | prog;
            key_att = gs->att;
            gs_vowel = gs->vowel;
            if (gs->layer_bank != 0xFF) { layered = 1; gs_layer = gs; }
        } else if (!g_hyb_on[prog]) return sc_note_on(part, note, vel, NULL, NULL);
        if (!hyb) {
            hyb = 1;
            hyb_pcm_tvf = (g_hyb_on[prog] >> 1) & 1;
            hyb_strings = (g_hyb_on[prog] >> 2) & 15;                  /* synth partials played as strings */
            hyb_drive = (g_hyb_on[prog] >> 6) & 3;                     /* overdrive (guitars) */
            raw = g_hyb_timbres + (size_t)prog * LA_TIMBRE_RAW;
            hyb_rec = prog;
            key_att = (g_hyb_att ? g_hyb_att[prog] : 0) + gm_keylevel_att(prog, note);
            /* common byte 13 bit 3: layered over the sampled voice (a synthesised
             * transient on a sample: the Marimba's strike); started below, once there is
             * room for both */
            layered = (raw[LA_TC_ENVMODE] & 8) != 0;
        }
    }
    if (hyb) vel = hyb_vel_floor(&g_part[part], hyb_rec, vel);
    /* a hybrid level offset below zero (louder) becomes a gain at the mix: as
     * an attenuation it would clip at A_base's ceiling (full output) */
    uint32_t hyb_gain = 4096;
    if (hyb && hyb_drive) {
        /* overdriven: the level offset is a gain after the drive (a master volume),
         * so the drive depends on the timbre and velocity only */
        /* and the SC-55 velocity law after it too: clipping flattens the
         * velocity the partials see (a sampled guitar keeps its dynamics) */
        int32_t a_ = key_att + (int32_t)la32_gm_vel_att[vel ? vel : 1];
        a_ = a_ < -64 ? -64 : a_ > 160 ? 160 : a_;
        hyb_gain = la_exp2_u32(((la_log_t)(-a_) << 20) + (12 << 24));         /* 2^(-att/16), Q12 */
        key_att = 0;
    } else if (hyb && key_att < 0) {
        int32_t up = key_att < -64 ? 64 : -key_att;                          /* at most 4 octaves (24 dB) */
        hyb_gain = la_exp2_u32(((la_log_t)up << 20) + (12 << 24));          /* 2^(up/16), Q12 */
        key_att = 0;
    }
    if (hyb) {
        /* MT-32 timbre in GM: no patch temp, no single assign */
    } else if (part == LA_RHYTHM_PART) {
        if (note < 24 || note > 108) return 0;
        const uint8_t *rs = g_rhythm_setup + (note - 24) * 4;
        uint8_t t = rs[0];
        /* Rhythm timbres R7 and R8 (by timbre number, any key) play on internal
         * keys 1 and 0; R7 first sends a note-off to key 0, so the closed
         * hi-hat chokes a ringing open hi-hat (the key-0 rule releases it).
         * The forced key also feeds keyfollow and bias. */
        if (t == 64 + 6) { note_off(part, 0); ikey = 1; knote = 1; }
        else if (t == 64 + 7) { ikey = 0; knote = 0; }
        /* single assign: a re-strike on the same internal key aborts the old note */
        for (uint32_t i = 0; i < LA_PARTIALS; i++) {
            la_voice_t *o = &g_voice[i];
            if (o->active && !o->aborting && o->part == part && o->ikey == ikey) {
                voice_abort(o);
                g_stall = (int)i;
                return 1;
            }
        }
        /* Numbering (manual, confirmed by aligned sweeps): 0..63 memory timbres, 64..93 rhythm timbres. */
        if (t < LA_MEM_TIMBRES) raw = g_timbre_mem + t * LA_TIMBRE_SLOT;
        else if (t >= 64 && t < 64 + LA_RHYTHM_TIMBRES) raw = la_rhythm_timbres[t - 64];
        else return 0;
        key_att = la32_level_att[clamp_u8(rs[1], 100)];
        pan = clamp_u8(rs[2], 14);
        rev_on = rs[3] ? 1 : 0;
    } else {
        rev_on = pt[LA_PATCH_REVERB] & 1;
        raw = g_timbre_temp + part * LA_TIMBRE_SLOT;
        key_shift = (int32_t)clamp_u8(pt[LA_PATCH_KEY_SHIFT], 48) - 24;     /* pitch offset; keyfollow uses the raw key */

        /* POLY 1 / POLY 2 (single assign): the old note on this key is aborted first */
        if (g_mode == LA_MODE_MT32 && (pt[LA_PATCH_ASSIGN_MODE] & 3) <= 1) {
            for (uint32_t i = 0; i < LA_PARTIALS; i++) {
                la_voice_t *o = &g_voice[i];
                if (o->active && !o->aborting && o->part == part && o->note == note) {
                    voice_abort(o);
                    g_stall = (int)i;
                    return 1;
                }
            }
        }
    }

    ctx.note     = (uint8_t)knote;
    ctx.key_shift = (int8_t)key_shift;
    ctx.velocity = vel;
    ctx.env_mode = raw[LA_TC_ENVMODE];
    ctx.bank     = g_bank;

    uint8_t mute = raw[LA_TC_MUTE] & 0xF;              /* partial mask: bit n = partial n+1 on */
    const la_structure_t *st[2] = {
        &la_structures[clamp_u8(hyb ? raw[LA_TC_STRUCT12] & 15 : raw[LA_TC_STRUCT12], 12)],   /* hybrid: bits 4-7 darkening */
        &la_structures[clamp_u8(hyb ? raw[LA_TC_STRUCT34] & 15 : raw[LA_TC_STRUCT34], 12)]
    };
    uint8_t types[4] = { st[0]->p1, st[0]->p2, st[1]->p1, st[1]->p2 };
    la_partial_c comp[4];
    uint32_t need = 0;
    ctx.vol_att = (hyb ? 0 : part_vol_att(part)) + key_att;      /* hybrid: the GM gain is applied at render */
    ctx.gm_banks = g_mode == LA_MODE_GM && !hyb;                   /* hybrid timbres use the MT-32 PCM slots */
    ctx.hires = g_mode == LA_MODE_GM && !hyb;                      /* hybrid: MT-32 resolution (the ring fold is 14-bit), scaled at the mix */
    ctx.gm_velocity = g_mode == LA_MODE_GM;                        /* hybrid too: GM songs are voiced for the SC-55's velocity law */
    ctx.pcm_tvf = hyb_pcm_tvf;                                     /* hybrid, opted in: PCM partials through their TVF */
    la_hyb_edit_t hx;
    if (hyb && !drum_hyb && hyb_edit(&g_part[part], hyb_rec, note, &hx)) ctx.edit = &hx;
#ifdef LA_TEST_NO_HYB_EDIT
    ctx.edit = NULL;
#endif
    if (g_mode == LA_MODE_GM && !g_part[part].rhythm) ctx.vowel = gs_vowel ? gs_vowel : la_gm_vowel[g_part[part].program & 127];   /* hybrid voices too */
    for (int i = 0; i < 4; i++) {
        if (!(mute & (1u << i))) { comp[i].type = LA_PT_OFF; continue; }
        /* 1st-gen ring quirk: the second partial of "ring + first" and both of
         * "ring only" skip the volume terms (spec 2.11) */
        uint8_t pm = st[i >> 1]->mode;
        uint8_t ring = pm == LA_PAIR_RING_P1 || pm == LA_PAIR_RING;
        uint8_t both = (mute >> (i & 2) & 3u) == 3u;
        ctx.skip_vol = (uint8_t)(ring && both && ((i & 1) || pm == LA_PAIR_RING));
        la_partial_compile(raw + LA_TIMBRE_COMMON + i * LA_PARTIAL_RAW, types[i], &ctx, &comp[i]);
        if ((hyb_strings >> i) & 1 && comp[i].type == LA_PT_SYNTH) {
            if (LA_BENCH_NO_STRINGS == 1) comp[i].type = LA_PT_OFF;
            else if (LA_BENCH_NO_STRINGS == 0) la_string_compile(raw + LA_TIMBRE_COMMON + i * LA_PARTIAL_RAW, &ctx, &comp[i]);
        }
        comp[i].no_interp = (uint8_t)(ring && both && (i & 1) && comp[i].type == LA_PT_PCM);
        comp[i].dc_block = (uint8_t)hyb;                           /* GM hybrid: no DC thump a note (la_partial.c) */
        if (comp[i].type != LA_PT_OFF) need++;
    }
    /* a layered note needs room for its sampled layer too: started first (its partial slots before
     * the timbre's), but only once both fit. (It was started before this check: a note that then had
     * to wait for a stolen voice started its layer again at each retry, and the new layer was the
     * next victim: Sorcery's E4 cycled 3 838 times in 10 s at 48 partial slots.) */
    uint32_t lneed = layered ? sc_layer_need(part, gs_layer) : 0;
    if (!need) { if (layered) sc_note_on(part, note, vel, raw, gs_layer); return 0; }

    uint32_t cost = 0, dcost = 0, str_need = 0, qx_need = 0;
    if (g_mode == LA_MODE_GM) {
        cost = 103 + (hyb_drive ? 610 : 0) + (hyb && ((raw[LA_TC_ENVMODE] >> 1) & 3) ? 73 : 0)
             + (hyb && hyb_rec < 256 && gm_lowcut_code[hyb_rec] ? 88 : 0);
        for (int i = 0; i < 4; i++) cost += partial_cost(&comp[i]);
        for (int i = 0; i < 4; i++) {
            if (comp[i].type == LA_PT_STRING) str_need++;
            if (comp[i].type == LA_PT_PCM && coded(comp[i].wave)) {
                dcost += LA_QX_DEC_CYCLES + LA_QX_READ_CYCLES;
                if (LA_QX_PLAYBACK) qx_need++;
            }
        }
    }
    uint32_t lcost = lneed ? 102 + 173 * lneed + (g_bank && g_bank->code ? (LA_QX_DEC_CYCLES + LA_QX_READ_CYCLES) * lneed : 0) : 0;
    if (LA_QX_PLAYBACK && lneed && g_bank && g_bank->code) qx_need += lneed;
    int short_str = str_need && str_free_rings() < str_need;
    int short_qx = qx_need && (qx_used_slots() + qx_need > LA_QX_READERS);
    int short_p = g_free_n < need + lneed || short_str || short_qx || gm_note_cap_full();
    if (short_p && !short_str && !short_qx && g_mode == LA_MODE_GM && !gm_note_cap_full() && gm_shed_slots(need + lneed)) return 1;   /* (waits for the fades) */
    int over = gm_over_budget(cost + dcost + lcost) || gm_over_partial_limit(need + lneed);
    if (over && !short_p && gm_shed(cost + dcost + lcost)) over = 0;   /* (masked voices lighter first) */
    if (short_p || over) {
        la_voice_t *victim = choose_victim(part, need + lneed, short_str ? 1 : short_qx ? 2 : 0);
        if (victim) {
            g_n_steal++;
            voice_abort(victim);
            g_stall = (int)(victim - g_voice);
            return 1;
        }
        if (short_p) return 0;                                     /* dropped (over the budget alone: it plays) */
    }
    if (layered) sc_note_on(part, note, vel, raw, gs_layer);
    la_voice_t *v = find_free_voice();
    if (!v) return 0;
    la_partial_t *slots[4];
    for (uint32_t i = 0; i < need; i++) slots[i] = &g_partial[g_free_stack[--g_free_n]];

    memset(v, 0, sizeof *v);
    v->active = 1;
    v->held = 1;
    v->note = note;
    v->ikey = ikey;
    v->cost = (uint16_t)cost;
    g_cost += cost;
    g_dec_cost += dcost;                                           /* (until the next block's recount) */
    v->hyb = hyb;
    v->drum_level = drum_level;
    v->sc_rev = drum_rev;
    v->sc_cho = drum_cho;
    v->sc_group = drum_group;
    v->comp = v->comp_tgt = 4096;
    v->hyb_gain_q12 = hyb_gain;
    v->drive = hyb_drive;
    v->lc_k = 0;
    if (hyb && hyb_rec < 256 && gm_lowcut_code[hyb_rec]) {
        /* the record's low cut: 20 Hz x 2^(code / 12), k = 2 pi fc / fs (Q15) */
        v->lc_k = (int32_t)la_exp2_u32(117568689 + (la_log_t)(((int64_t)gm_lowcut_code[hyb_rec] << 24) / 12));
        memset(v->lc_s, 0, sizeof v->lc_s);
    }
    if (hyb) {
        /* timbre common byte 13 (bit 0: envelope mode): bits 1-2 body type, 4-7 its send */
        v->body = (raw[LA_TC_ENVMODE] >> 1) & 3;
        v->body_lvl = raw[LA_TC_ENVMODE] >> 4;
        /* byte 12 (bits 0-3: partial mask): bits 4-5 tremolo depth +-1.5 / 3 / 4.5 dB,
         * bits 6-7 its rate 5.5 / 7 / 9 / 11 Hz (Tremolo Strings: the SC-55's 11 Hz, +-2.7 dB) */
        static const int32_t trem_k[4] = { 0, 9568, 16345, 21137 };       /* 1 - 10^(-2 D / 20) */
        static const uint32_t trem_inc[4] = { 738198, 939524, 1207959, 1476395 };   /* f / 32000 x 2^32 */
        v->trem_k = trem_k[(raw[LA_TC_MUTE] >> 4) & 3];
        v->trem_inc = trem_inc[raw[LA_TC_MUTE] >> 6];
        v->trem_ph = 0;
        /* no tremolo: the rate bits widen the stereo pairs instead (1 / 2 / 4 / 6 steps; Brass Section's two players) */
        static const uint8_t spread[4] = { 1, 2, 4, 6 };
        v->spread = v->trem_k ? 1 : spread[raw[LA_TC_MUTE] >> 6];
    }
    v->drv_rel = 32768;
    v->drv_n = 0;
    if (hyb_drive) {
        /* partial 1's TVF bias point / level / envelope time keyfollow: pre-clip
         * high-pass 50 x 2^(bp/16) Hz, cabinet 2.5 kHz x 2^(bl/7), post high-pass
         * 20 x 2^(v/16) Hz or off (one-pole k = 1 - e^(-2 pi f / fs), Q15) */
        const uint8_t *r1 = raw + LA_TIMBRE_COMMON;
        uint32_t bp = r1[LA_TP_TVF_BIAS_PT] > 96 ? 96 : r1[LA_TP_TVF_BIAS_PT];
        uint32_t bl = r1[LA_TP_TVF_BIAS_LVL] > 14 ? 14 : r1[LA_TP_TVF_BIAS_LVL];
        uint32_t pv = r1[LA_TP_TVF_ENV_TKF] > 96 ? 96 : r1[LA_TP_TVF_ENV_TKF];
        v->drv_hard = r1[LA_TP_PW_VELO] & 15;                                   /* PW velocity byte (unused by strings): shape, scoop, presence */
        /* presence follows the key as a transposed sample's brightness does: none at
         * C3 and below (Doom's riffs, fitted without it), full from C4 */
        int32_t kq = ((int32_t)note - 48) * 256 / 12;
        v->drv_pres_q8 = ((v->drv_hard >> 2) & 3) * (kq < 0 ? 0 : kq > 256 ? 256 : kq);
        v->drv_kpost = 0;
        for (int k = 0; k < 3; k++) {
            if (k == 2 && !pv) break;
            /* f in Hz (Q8 log2): 50 x 2^(bp/16) or 2500 x 2^(bl/7); w = 2 pi f / fs, k = 1 - 2^(-w log2 e) */
            la_log_t l2f = k == 0 ? (la_log_t)94688194 + (la_log_t)(((int64_t)bp << 24) / 16)       /* log2(50), Q24 */
                         : k == 1 ? (la_log_t)189376389 + (la_log_t)(((int64_t)bl << 24) / 7)        /* log2(2500) */
                                  : (la_log_t)72509921 + (la_log_t)(((int64_t)pv << 24) / 16);        /* log2(20) */
            la_log_t lw = l2f + (la_log_t)(-197728245);                                                 /* + log2(2 pi log2 e / 32000) */
            uint32_t w_q24 = la_exp2_u32(lw + (24 << 24));                                          /* w log2 e, Q24 */
            int32_t kk = 32768 - (int32_t)(la_gain_q30(-(la_log_t)w_q24) >> 15);
            if (k == 0) v->drv_khp = kk; else if (k == 1) v->drv_kcab = kk; else v->drv_kpost = kk;
        }
    }
    v->part = part;
    v->pan = pan;
    v->age = g_age++;
    v->t0 = g_blocks; v->glide = g_new_glide; v->glide_step = g_new_glide_step; v->detune = g_new_detune;
    v->key_att = key_att;
    v->rev_on = rev_on;
    v->pair_mode[0] = st[0]->mode;
    v->pair_mode[1] = st[1]->mode;
    uint32_t k = 0;
    for (int i = 0; i < 4; i++) {
        if (comp[i].type == LA_PT_OFF) continue;
        v->partial[i] = slots[k++];
        g_partial_owner[v->partial[i] - g_partial] = (uint8_t)(v - g_voice);
        la_partial_start(v->partial[i], &comp[i]);
        if (hyb) la_darken_setup(&v->partial[i]->dk, raw[LA_TC_STRUCT12] >> 4, raw[LA_TC_STRUCT34] >> 4, (int32_t)note);
        if (comp[i].type == LA_PT_STRING) {
            uint32_t slot = (uint32_t)(v->partial[i] - g_partial);
            for (uint32_t r = 0; r < LA_STR_RINGS; r++)
                if (!g_str_owner[r]) { g_str_owner[r] = (uint8_t)(slot + 1); v->partial[i]->str_buf = (int16_t *)(void *)g_str_buf[r]; break; }
        }
    }
    for (int pair = 0; pair < 2; pair++) {
        /* partial slots 4-7, 12-15, 20-23, 28-31 are output inverted (first partial's slot) */
        const la_partial_t *first = v->partial[2 * pair] ? v->partial[2 * pair] : v->partial[2 * pair + 1];
        v->pair_sign[pair] = (int8_t)(first && ((((uint32_t)(first - g_partial)) >> 2) & 1u) ? -1 : 1);
    }
    recount_usage();
    return 0;
}

static void note_off(uint8_t part, uint8_t note)
{
    for (uint32_t i = 0; i < LA_PARTIALS; i++) {
        la_voice_t *v = &g_voice[i];
        /* matched by internal key: the MIDI key, or a rhythm hi-hat's forced key */
        if (!v->active || !v->held || v->part != part || (v->sc ? v->note : v->ikey) != note) continue;
        v->held = 0;
        /* internal key 0 releases even with the pedal down */
        if (g_part[part].sustain && !g_part[part].rhythm && v->ikey != 0) {
            v->sustained = 1;
            abort_unison_string(v, 20u);
        }
        else if (g_mode == LA_MODE_GM && (v->hyb || v->sc) && g_blocks - v->t0 < voice_gate(v)) { v->off_pending = 1; v->off_at = voice_gate(v); }
        else voice_release(v, 1);
    }
}

static void all_notes_off(uint8_t part, int force)
{
    for (uint32_t i = 0; i < LA_PARTIALS; i++) {
        la_voice_t *v = &g_voice[i];
        if (!v->active || v->part != part) continue;
        if (force) { voice_free(v); continue; }
        v->held = 0;
        v->sustained = 0;
        v->off_pending = 0;
        voice_release(v, 0);
    }
}

static void sustain(uint8_t part, int down)
{
    g_part[part].sustain = (uint8_t)down;
    if (down) return;
    for (uint32_t i = 0; i < LA_PARTIALS; i++) {
        la_voice_t *v = &g_voice[i];
        if (v->active && v->sustained && v->part == part) { v->sustained = 0; voice_release(v, 1); }
    }
}

/* ---------------------------------------------------------------------- */
/* MIDI                                                                    */

void la_midi_byte(uint8_t b)
{
    la_midi_parser_feed(&g_parser, b, parser_cb, NULL);
}

/* While a note is being aborted, MIDI processing stalls (spec 2.10): events
 * queue up and the stalled note-on is retried first. */
static void queue_back(const uint8_t *m, size_t len)
{
    if (g_q_n >= LA_MIDI_QUEUE) return;                         /* overflow: drop */
    la_qev_t *e = &g_queue[(g_q_head + g_q_n) % LA_MIDI_QUEUE];
    e->len = (uint8_t)(len > 3 ? 3 : len);
    memcpy(e->m, m, e->len);
    g_q_n++;
}

static void queue_front(const uint8_t *m, size_t len)
{
    if (g_q_n >= LA_MIDI_QUEUE) return;
    g_q_head = (g_q_head + LA_MIDI_QUEUE - 1) % LA_MIDI_QUEUE;
    la_qev_t *e = &g_queue[g_q_head];
    e->len = (uint8_t)(len > 3 ? 3 : len);
    memcpy(e->m, m, e->len);
    g_q_n++;
}

static void midi_dispatch(const uint8_t *m, size_t len);

static void program_change_gm(uint8_t part, uint8_t prog)
{
    la_part_t *p = &g_part[part];
    p->program = prog & 0x7F;
    p->bank = p->bank_msb;                     /* bank select takes effect here (GS) */
    if (p->rhythm) drum_map_reset(p->rhythm == 2 ? 1 : 0);   /* the kit reloads from ROM: drum setup edits gone */
}

static void queue_drain(void)
{
    while (g_q_n && g_stall == -1) {
        la_qev_t e = g_queue[g_q_head];
        g_q_head = (g_q_head + 1) % LA_MIDI_QUEUE;
        g_q_n--;
        midi_dispatch(e.m, e.len);
    }
}

void la_midi_event(const uint8_t *m, size_t len)
{
    if (len == 0) return;
    if ((g_stall != -1 || g_q_n) && len <= 3) { queue_back(m, len); return; }
    midi_dispatch(m, len);
}

/* GM: RPN fine (0/1, 14 bit, +-100 cents) and coarse (0/2, +-24 semitones) tune into the bend */
static void part_tune(uint8_t part)
{
    la_part_t *p = &g_part[part];
    int32_t fine = (int32_t)(((uint32_t)p->fine_msb << 7) | p->fine_lsb) - 8192;          /* 8192 = 100 cents */
    int32_t coarse = (int32_t)p->coarse - 64;
    coarse = coarse < -24 ? -24 : coarse > 24 ? 24 : coarse;
    la_log_t t = (la_log_t)(((int64_t)fine * LA_SEMITONE_Q24) >> 13) + coarse * LA_SEMITONE_Q24;
    p->bend_log += t - p->tune_log;
    p->tune_log = t;
}

/* GM: the GS part key shift (melodic parts) */
static uint8_t gm_key(uint8_t part, uint8_t note)
{
    const la_part_t *p = &g_part[part];
    if (g_mode != LA_MODE_GM || !p->key_shift || p->rhythm) return note;
    int32_t k = (int32_t)note + p->key_shift;
    return (uint8_t)(k < 0 ? 0 : k > 127 ? 127 : k);
}

/* GM mono mode: a new note ends the part's other held notes */
static void mono_release(uint8_t part, uint8_t keep)
{
    for (uint32_t i = 0; i < LA_PARTIALS; i++) {
        la_voice_t *v = &g_voice[i];
        if (v->active && v->held && v->part == part && v->note != keep) note_off(part, v->note);
    }
}

static int8_t edit_step(uint8_t v) { return (int8_t)((int32_t)v - 64); }

/* GM: NRPN data entry (GS): part tone edits, drum key edits */
static void gs_nrpn(uint8_t part, uint8_t v)
{
    la_part_t *p = &g_part[part];
    uint8_t lsb = p->nrpn_lsb;
    if (p->nrpn_msb == 1) {
        la_sc_edit_t *e = &p->edit;
        switch (lsb) {
        case 0x08: e->vib_rate = edit_step(v); break;
        case 0x09: e->vib_depth = edit_step(v); break;
        case 0x0A: e->vib_delay = edit_step(v); break;
        case 0x20: e->cutoff = edit_step(v); break;
        case 0x21: e->resonance = edit_step(v); break;
        case 0x63: e->attack = edit_step(v); break;
        case 0x64: e->decay = edit_step(v); break;
        case 0x66: e->release = edit_step(v); break;
        default: break;
        }
        return;
    }
    if (!p->rhythm || p->nrpn_msb < 0x18 || p->nrpn_msb > 0x1E) return;
    la_drum_edit_t *d = &g_drum_edit[p->rhythm - 1][lsb];
    switch (p->nrpn_msb) {
    case 0x18: d->pitch = edit_step(v); break;
    case 0x1A: d->level = v; break;
    case 0x1C: d->pan = v; break;
    case 0x1D: d->rev = v; break;
    case 0x1E: d->cho = v; break;
    default: break;                            /* 14..17 (SC-88 drum filter/envelope): not on the SC-55 */
    }
}

static void part_dispatch(uint8_t part, const uint8_t *m, size_t len, int first);

static void midi_dispatch(const uint8_t *m, size_t len)
{
    if (len == 0) return;
    uint8_t st = m[0];
    if (st == 0xF0) { mt32_sysex(m, len); return; }
    if (st >= 0xF0) return;                    /* other system messages */
    uint8_t ch = st & 0x0Fu;
    uint8_t part = g_chan_part[ch];
    if (part == 0xFF) return;
    part_dispatch(part, m, len, 1);
    /* GM: every other part receiving on the channel plays too (GS 40 1x 02, reference side) */
    if (g_mode == LA_MODE_GM)
        for (uint32_t q = part + 1u; q < LA_PARTS; q++)
            if (g_part[q].channel == ch) part_dispatch((uint8_t)q, m, len, 0);
}

/* first: the channel's first part (a note-on that must wait re-queues the message once) */
static void part_dispatch(uint8_t part, const uint8_t *m, size_t len, int first)
{
    uint8_t st = m[0];
    la_part_t *p = &g_part[part];
    uint8_t *pt = g_patch_temp + part * LA_PATCH_TEMP_STRIDE;

    switch (st & 0xF0u) {
    case 0x90:
        if (len < 3) return;
        if (m[2]) {
            uint8_t n = gm_key(part, m[1] & 0x7F);
            uint8_t vel = m[2] & 0x7F;
            if (g_mode == LA_MODE_GM) {
                if ((m[1] & 0x7F) < p->key_lo || (m[1] & 0x7F) > p->key_hi) break;      /* key range */
                if (p->vs_depth != 64 || p->vs_offset != 64) {                           /* velocity sense */
                    int32_t v2 = ((int32_t)vel * p->vs_depth) / 64 + 2 * ((int32_t)p->vs_offset - 64);
                    vel = (uint8_t)(v2 < 1 ? 1 : v2 > 127 ? 127 : v2);
                }
                if (p->mono && !p->rhythm) mono_release(part, n);
                if (!p->rhythm) {
                    uint8_t from = p->porta_ctl != 0xFF ? p->porta_ctl : p->porta ? p->last_key : n;
                    if (from != n) {
                        g_new_glide = ((la_log_t)from - (la_log_t)n) * LA_SEMITONE_Q24;
                        g_new_glide_step = (la_log_t)g_porta_step[p->porta_time & 127];
                    }
                    g_new_detune = ((la_log_t)p->scale[n % 12] * LA_SEMITONE_Q24) / 100;
                }
            }
            int stall = note_on(part, n, vel);
            g_new_glide = g_new_glide_step = g_new_detune = 0;
            if (!stall && g_mode == LA_MODE_GM) p->porta_ctl = 0xFF;
            if (stall && first) queue_front(m, len);
            else if (g_mode == LA_MODE_GM && !p->rhythm) p->last_key = n;
        }
        else note_off(part, gm_key(part, m[1] & 0x7F));
        break;
    case 0x80:
        if (len < 3) return;
        note_off(part, gm_key(part, m[1] & 0x7F));
        break;
    case 0xB0:
        if (len < 3) return;
        switch (m[1]) {
        case 0:   p->bank_msb = m[2] & 0x7F; break;
        case 32:  p->bank_lsb = m[2] & 0x7F; break;
        case 101: p->rpn_msb = m[2] & 0x7F; p->param_nrpn = 0; break;
        case 100: p->rpn_lsb = m[2] & 0x7F; p->param_nrpn = 0; break;
        case 99:  if (g_mode == LA_MODE_GM) { p->nrpn_msb = m[2] & 0x7F; p->param_nrpn = 1; } break;
        case 98:  if (g_mode == LA_MODE_GM) { p->nrpn_lsb = m[2] & 0x7F; p->param_nrpn = 1; } break;
        case 6:
            if (g_mode == LA_MODE_GM && p->param_nrpn) { if (p->rx_nrpn) gs_nrpn(part, m[2] & 0x7F); break; }
            if (p->rpn_msb == 0 && p->rpn_lsb == 0) p->bend_range = clamp_u8(m[2] & 0x7F, 24);
            else if (g_mode == LA_MODE_GM && p->rpn_msb == 0 && p->rpn_lsb == 1) { p->fine_msb = m[2] & 0x7F; p->fine_lsb = 0; part_tune(part); }
            else if (g_mode == LA_MODE_GM && p->rpn_msb == 0 && p->rpn_lsb == 2) { p->coarse = m[2] & 0x7F; part_tune(part); }
            break;
        case 38:                               /* data entry LSB: RPN fine tune */
            if (g_mode == LA_MODE_GM && !p->param_nrpn && p->rpn_msb == 0 && p->rpn_lsb == 1) { p->fine_lsb = m[2] & 0x7F; part_tune(part); }
            break;
        case 65:  if (g_mode == LA_MODE_GM) p->porta = (m[2] & 0x7F) >= 64; break;
        case 5:   if (g_mode == LA_MODE_GM) p->porta_time = m[2] & 0x7F; break;
        case 84:  if (g_mode == LA_MODE_GM) p->porta_ctl = m[2] & 0x7F; break;
        case 126: if (g_mode == LA_MODE_GM) { all_notes_off(part, 0); p->mono = 1; } break;
        case 127: if (g_mode == LA_MODE_GM) { all_notes_off(part, 0); p->mono = 0; } break;
        case 1:
            p->mod = (la_log_t)(((int32_t)(m[2] & 0x7F) * LA_OCTAVE_Q24) / 127); p->mod_raw = m[2] & 0x7F;
            if (g_mode == LA_MODE_GM && p->mod_dest != 10) p->mod = (la_log_t)(((int64_t)p->mod * p->mod_dest) / 10);
            break;
        case 7:   pt[LA_PATCH_OUTPUT_LEVEL] = (uint8_t)(((uint32_t)(m[2] & 0x7F) * 100u) / 127u); p->cc7 = m[2] & 0x7F; break;
        /* MT-32 panpot = value / 9 (measured: the even positions change at multiples of 18) */
        case 10:  pt[LA_PATCH_PANPOT] = (uint8_t)((m[2] & 0x7F) / 9u); p->cc10 = m[2] & 0x7F; break;
        case 11:  p->expr = (uint8_t)(((m[2] & 0x7F) * 100) / 127); p->cc11 = m[2] & 0x7F; break;
        case 91:  p->rev_send = ((int32_t)(m[2] & 0x7F) * 32767) / 127; p->cc91 = m[2] & 0x7F; break;
        case 93:  p->cc93 = m[2] & 0x7F; break;
        case 64:  sustain(part, (m[2] & 0x7F) >= 64); break;
        case 121: p->bend_log = p->tune_log; p->bend_raw = 0; p->expr = 100; p->mod = 0; p->cc11 = 127; p->mod_raw = 0; sustain(part, 0); break;
        case 120: all_notes_off(part, 1); break;
        case 123: all_notes_off(part, 0); break;
        default: break;
        }
        break;
    case 0xC0:
        if (len < 2) return;
        if (g_mode == LA_MODE_GM) {
            program_change_gm(part, m[1] & 0x7F);
        } else {
            la_part_program(part, m[1] & 0x7F);
        }
        break;
    case 0xE0: {
        if (len < 3) return;
        int32_t bend = (int32_t)(((uint32_t)(m[2] & 0x7F) << 7) | (m[1] & 0x7F)) - 8192;
        uint8_t range = g_mode == LA_MODE_GM ? p->bend_range
                      : (part == LA_RHYTHM_PART ? 0 : clamp_u8(pt[LA_PATCH_BENDER_RANGE], 24));
        p->bend_log = (la_log_t)(((int64_t)bend * LA_SEMITONE_Q24 * range) >> 13);
        p->bend_raw = bend;
        p->bend_log += p->tune_log;
        break;
    }
    default:
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* Render                                                                  */

/* Linear pan, 8 positions (odd values round down), 0 = right, 14 = left (ADR-0004). */
/* Pan gain for k = 0..14 (even for normal structures): round(k x 8192 / 14), Q13 */
static inline int32_t pan_g(uint32_t k) { return (int32_t)((k * 8192u + 7u) / 14u); }

/* Fold to 14-bit two's complement (|x| >= 8192 wraps), spec 2.11 */
static inline int32_t fold14(int32_t x) { return ((x + 8192) & 16383) - 8192; }

/* GM bus units (16-bit + LA_GM_EXTRA_BITS) to the SC-55's 20-bit mixing
 * domain: x 2 x gain / 2^(8+3) x 16 */
static inline int32_t sat20(int64_t v) { return v > 0x7FFFF ? 0x7FFFF : v < -0x80000 ? -0x80000 : (int32_t)v; }
LA_INLINE int32_t sat20_32(int32_t v)
{
#ifdef __PI32V2__
    return __builtin_pi32v2_qasl(v, 12) >> 12;
#else
    return v > 0x7FFFF ? 0x7FFFF : v < -0x80000 ? -0x80000 : v;
#endif
}
/* x 284 / 64 into 20 bits: in 32 bits while |x| < 2^22 (the product stays under 2^31), else 64 */
static inline int32_t gm_to20(int32_t x)
{
    if ((uint32_t)x + (1u << 22) < (1u << 23)) return sat20_32((x * LA_GM_OUT_GAIN_Q8) >> 6);
    return sat20(((int64_t)x * LA_GM_OUT_GAIN_Q8) >> 6);
}

/* +-2 LSB of the 16-bit output (20-bit units) from the 16-bit LFSR */
static inline int32_t gm_dither(void)
{
    for (int k = 0; k < 6; k++) {
        uint16_t b = (uint16_t)((g_gm_lfsr ^ (g_gm_lfsr >> 1) ^ (g_gm_lfsr >> 7) ^ (g_gm_lfsr >> 12)) & 1u);
        g_gm_lfsr = (uint16_t)((g_gm_lfsr >> 1) | (b << 15));
    }
    return (int32_t)(g_gm_lfsr & 0x3F) - 32;
}

/* Output stage for listening: boost, then a soft clip with a knee: linear to half scale (-6 dBFS),
 * above it y = T + w d / (w + d) (d = |x| - T, w = 1 - T: the same level and slope at the knee,
 * full scale only as d grows without bound). Takes the 20-bit mix, so the boost does not amplify a
 * 16-bit truncation. (Was y = x / (1 + |x|), which compressed at every level.) */
static inline int32_t gm_soft_clip(int32_t x20)
{
    /* 32-bit throughout (the device's 64-bit division is a library call): |x20| < 2^19, so
     * |u| < 2^19 x 320 / 4096 < 2^16 and 16384 d < 2^30 */
    int32_t u = (x20 * LA_GM_BOOST_Q8) >> 12;                 /* Q15, 32768 = full scale */
    int32_t au = u < 0 ? -u : u;
    if (au > 16384) {
        int32_t d = au - 16384;
        au = 16384 + (int32_t)((16384u * (uint32_t)d) / (uint32_t)(16384 + d));   /* < 32768 */
    }
    if (au > 32767) au = 32767;
    return u < 0 ? -au : au;
}

static inline uint32_t peak4_lr(const int32_t *l, const int32_t *r)
{
    uint32_t pk = 0;
    for (uint32_t i = 0; i < LA_BLOCK; i += 8) {
        uint32_t al = (uint32_t)(l[i] < 0 ? -l[i] : l[i]);
        uint32_t ar = (uint32_t)(r[i] < 0 ? -r[i] : r[i]);
        if (al > pk) pk = al;
        if (ar > pk) pk = ar;
    }
    return pk;
}

static uint8_t meter_log_u8(uint32_t pk)
{
    if (pk < 64u) return 0;
    int msb = 31 - __builtin_clz(pk);
    uint32_t frac = (pk >> (msb - 4)) & 15u;
    uint32_t v = (uint32_t)(msb - 6) * 24u + frac + (frac >> 1);
    return (uint8_t)(v > 255u ? 255u : v);
}

/* Render one voice into acc (and bus, which is acc->bus or a temp buffer under g_dbg_solo).
 * Never mutates shared allocator pools; sets v->dead = 1 when finished for post-pass cleanup. */
static void voice_render_block(la_voice_t *v, la_mix_acc_t *acc, int32_t *bus, uint8_t worker)
{
    v->meter = 0;
    int32_t *bus_rd = acc->bus_rd;
    int32_t *rev = acc->rev;
    if (v->glide) {                                        /* GM portamento: linear toward the note */
        if (v->glide > 0) v->glide = v->glide > v->glide_step ? v->glide - v->glide_step : 0;
        else v->glide = -v->glide > v->glide_step ? v->glide + v->glide_step : 0;
    }
    const la_part_t *p = &g_part[v->part];
    const uint8_t *pt = g_patch_temp + v->part * LA_PATCH_TEMP_STRIDE;
    la_part_mod_t mod;
    int32_t a[LA_BLOCK], b[LA_BLOCK];
    int32_t left[LA_BLOCK], right[LA_BLOCK];
    int any = 0;
    uint8_t pan = p->rhythm ? v->pan : clamp_u8(pt[LA_PATCH_PANPOT], 14);
    if (v->hyb) pan = (uint8_t)(14 - pan);                         /* MT-32 pan runs 0 = right; GM's 0 = left */

    mod.bend = p->bend_log + v->glide + v->detune;
    mod.tune = g_tune_log;
    mod.mod  = p->mod;
    mod.bank = g_bank;
    mod.vol_att = (v->hyb ? 0 : part_vol_att(v->part)) + v->key_att;
    mod.defer_formant = 1;
    mod.defer_dcb = 1;
    mod.worker = worker;
    mod.share_str_A = 0;

    memset(left, 0, sizeof left);
    memset(right, 0, sizeof right);
    if (v->sc) {
        /* GM: SC-55-style partials, each with its own pan (partial + drum + part) */
        la_sc_mod_t sm;
        sm.bend = p->bend_log + v->glide + v->detune; sm.tune = g_tune_log; sm.mod = p->mod_raw; sm.mod_dest = p->mod_dest; sm.bank = g_bank;
        sm.part_gain_q15 = gm_part_gain(v, p, v->drum_level);
        if (v->comp_tgt != 4096) sm.part_gain_q15 = (int32_t)(((int64_t)sm.part_gain_q15 * shed_comp(v)) >> 12);
        int32_t mono[LA_BLOCK];
        memset(mono, 0, sizeof mono);
        int alive = 0;
        for (int k = 0; k < 4; k++) {
            la_partial_t *pa = v->partial[k];
            if (!pa || !pa->alive) continue;
            if (!la_sc_render(&pa->sc, &sm, a, pa->aborting)) { pa->alive = 0; continue; }
            la_darken_block(&pa->dk, a);
            shed_block(pa, a);
            alive = 1;
            int32_t gl, gr;
            la_sc_pan_gains(pa->sc.pan + ((int32_t)p->cc10 - 64), &gl, &gr);
#ifdef __PI32V2__
            __asm__("" : "+r"(gl), "+r"(gr));
#endif
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                mono[i] += a[i];
                left[i]  += (int32_t)(((int64_t)a[i] * gl) >> 14);
                right[i] += (int32_t)(((int64_t)a[i] * gr) >> 14);
            }
        }
        if (!alive) { v->dead = 1; return; }
        {
            uint32_t mpk = peak4_lr(left, right);
            v->meter = (uint16_t)(mpk > 65535u ? 65535u : mpk);
        }
        /* sends: post-TVA, pre-pan, mono; ADDH(sum, P(voice20, send)) */
        int32_t rs = (p->cc91 * v->sc_rev) / 127, cs = (p->cc93 * v->sc_cho) / 127;
        uint32_t lv = 0;
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            bus[2 * i] += left[i]; bus[2 * i + 1] += right[i];
#if LA_GM_SHED_RATIO
            lv += (uint32_t)(left[i] < 0 ? -left[i] : left[i]) + (uint32_t)(right[i] < 0 ? -right[i] : right[i]);
#endif
        }
        if (rs && cs) {
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t v20 = (gm_to20(mono[i]) * 11585) >> 14;      /* pan table's centre (-3 dB) is the voice's unity */
                int32_t mr = la_sc_p(v20, rs); acc->sc_rev[i] += (mr >> 1) + (mr & 1);
                int32_t mc = la_sc_p(v20, cs); acc->sc_cho[i] += (mc >> 1) + (mc & 1);
            }
        } else if (rs) {
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t v20 = (gm_to20(mono[i]) * 11585) >> 14;
                int32_t mr = la_sc_p(v20, rs); acc->sc_rev[i] += (mr >> 1) + (mr & 1);
            }
        } else if (cs) {
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t v20 = (gm_to20(mono[i]) * 11585) >> 14;
                int32_t mc = la_sc_p(v20, cs); acc->sc_cho[i] += (mc >> 1) + (mc & 1);
            }
        }
#if LA_GM_SHED_RATIO
        v->lvl = (uint32_t)((int32_t)v->lvl + (((int32_t)lv - (int32_t)v->lvl) >> 2));
#else
        (void)lv;
#endif
        (void)rev;
        return;
    }

    for (int pair = 0; pair < 2; pair++) {
        la_partial_t *p1 = v->partial[2 * pair], *p2 = v->partial[2 * pair + 1];
        uint8_t mode = v->pair_mode[pair];
        uint8_t ring = (mode == LA_PAIR_RING_P1 || mode == LA_PAIR_RING) && p1 && p2;
        mod.share_str_A = 0;
        int ha = p1 && la_partial_render(p1, &mod, a);
        /* Unison string pair: reuse partner's strike level to halve cold chord spikes. */
        if (ha && p1->c.type == LA_PT_STRING && p1->str_init && p2 && p2->alive &&
            p2->c.type == LA_PT_STRING && !p2->str_init &&
            p1->c.str_hammer_w == p2->c.str_hammer_w && p1->c.str_pos_q15 == p2->c.str_pos_q15 &&
            p1->c.str_eq_f == p2->c.str_eq_f && p1->c.str_noise_n == p2->c.str_noise_n &&
            p1->c.str_click_q15 == p2->c.str_click_q15 && p1->c.str_stiff == p2->c.str_stiff) {
            mod.share_str_A = p1->str_A;
        }
        int hb = p2 && la_partial_render(p2, &mod, b);
        mod.share_str_A = 0;
        if (ha) la_darken_block(&p1->dk, a);
        if (hb) la_darken_block(&p2->dk, b);
        if (v->hyb) {                                              /* GM: levels for shedding, and its fades */
            if (ha) shed_block(p1, a);
            if (hb) shed_block(p2, b);
        }
        if (ring) {
            /* lifetime: the pair ends with its first partial; "ring only" also with its second */
            if (!ha) { if (p2) p2->alive = 0; hb = 0; }
            if (mode == LA_PAIR_RING && !hb) { p1->alive = 0; ha = 0; }
        }
        if (!ha && !hb) continue;
        if (!ha) memset(a, 0, sizeof a);
        if (!hb) memset(b, 0, sizeof b);
        any = 1;
        int32_t sign = v->pair_sign[pair];                         /* (set at the start: kept when a partial is shed) */
#ifdef LA_DIAG_NO_SLOT_SIGN
        sign = 1;                                                  /* diagnostic renders only: no slot polarity */
#endif
        int fv1 = ha && p1->c.type == LA_PT_SYNTH && !p1->c.noise && p1->c.vowel;
        int fv2 = hb && p2->c.type == LA_PT_SYNTH && !p2->c.noise && p2->c.vowel;
        int dcb1 = ha && p1->c.dc_block && (p1->c.type == LA_PT_STRING || (p1->c.type == LA_PT_SYNTH && !p1->c.noise));
        int dcb2 = hb && p2->c.dc_block && (p2->c.type == LA_PT_STRING || (p2->c.type == LA_PT_SYNTH && !p2->c.noise));
        if (!ring && (mode == LA_PAIR_RING_P1 || mode == LA_PAIR_RING)) mode = LA_PAIR_MIX;   /* a muted partner: no ring */
        if (mode == LA_PAIR_STEREO) {
            if (fv1) la_partial_formant(p1, a);
            if (fv2) la_partial_formant(p2, b);
            if (dcb1) la_partial_dc_block(p1, a, p1->dcb_A0, p1->dcb_A1);
            if (dcb2) la_partial_dc_block(p2, b, p2->dcb_A0, p2->dcb_A1);
            /* spread around the part pan: even positions used directly. GM hybrid: one step
             * either side of the part pan (the SC-55's voice is mono until its effects; the
             * MT-32 spread made two detuned partials "one wide violin", L/R correlation -0.03) */
            uint32_t kf = (pan > 7 ? pan - 7u : 0u) * 2u, ks = (pan < 7 ? pan : 7u) * 2u;
            if (v->hyb) { uint32_t w = v->spread; kf = pan + w < 14u ? pan + w : 14u; ks = pan > w ? pan - w : 0u; }
            int32_t l1 = pan_g(kf), r1 = pan_g(14 - kf), l2 = pan_g(ks), r2 = pan_g(14 - ks);
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                left[i]  += sign * (((a[i] * l1) >> 13) + ((b[i] * l2) >> 13));
                right[i] += sign * (((a[i] * r1) >> 13) + ((b[i] * r2) >> 13));
            }
            continue;
        }
        uint32_t kl = v->hyb ? pan : (pan & 14u);                     /* GM hybrid: centred (the MT-32's even positions put pan 7 at 6) */
        int32_t gl = pan_g(kl), gr = pan_g(14u - kl);
        /* the pair's mode, outside the sample loop (a taken branch costs as much as six plain instructions) */
        if (mode == LA_PAIR_MIX) {
            int summed = 0;
            /* Linear formant bank shared by both partials in a pair: sum first and filter once. */
            if (fv1 && fv2 && p1->c.vowel == p2->c.vowel && p1->c.fm_mode == p2->c.fm_mode &&
                p1->c.fm_tilt_k == p2->c.fm_tilt_k && p1->c.fm_a1[0] == p2->c.fm_a1[0]) {
                for (uint32_t i = 0; i < LA_BLOCK; i++) { a[i] += b[i]; b[i] = 0; }
                la_partial_formant(p1, a);
                summed = 1;
            } else {
                if (fv1) la_partial_formant(p1, a);
                if (fv2) la_partial_formant(p2, b);
            }
            /* Linear DC block + quarter-pitch HPF shared across a same-type pair. */
            if (summed) {
                if (dcb1 || dcb2)
                    la_partial_dc_block(p1, a, (dcb1 ? p1->dcb_A0 : 0) + (dcb2 ? p2->dcb_A0 : 0),
                                        (dcb1 ? p1->dcb_A1 : 0) + (dcb2 ? p2->dcb_A1 : 0));
            } else if (dcb1 && dcb2 && p1->c.type == p2->c.type) {
                for (uint32_t i = 0; i < LA_BLOCK; i++) { a[i] += b[i]; b[i] = 0; }
                la_partial_dc_block(p1, a, p1->dcb_A0 + p2->dcb_A0, p1->dcb_A1 + p2->dcb_A1);
                summed = 1;
            } else {
                if (dcb1) la_partial_dc_block(p1, a, p1->dcb_A0, p1->dcb_A1);
                if (dcb2) la_partial_dc_block(p2, b, p2->dcb_A0, p2->dcb_A1);
            }
#if !LA_GM_SHED_RATIO
            /* Single-pair GM hybrid without drive/lowcut/tremolo: fold part gain into pan/send
             * gains and accumulate straight onto bus/body/FX sends, skipping left[]/right[]. */
            if (v->hyb && !v->drive && !v->lc_k && !v->trem_k && pair == 0 &&
                (!v->partial[2] || !v->partial[2]->alive) && (!v->partial[3] || !v->partial[3]->alive)) {
                int64_t pg64 = gm_part_gain(v, p, v->drum_level);
                pg64 = (pg64 * v->hyb_gain_q12) >> 12;
                if (v->comp_tgt != 4096) pg64 = (pg64 * shed_comp(v)) >> 12;
                int32_t pg = (int32_t)pg64;
                int32_t fl = (int32_t)(((int64_t)sign * gl * pg) >> 13);
                int32_t fr = (int32_t)(((int64_t)sign * gr * pg) >> 13);
                int32_t rs = (p->cc91 * v->sc_rev) / 127, cs = (p->cc93 * v->sc_cho) / 127;
                int32_t bl = v->body ? v->body_lvl : 0;
                int32_t *bin = v->body ? acc->body_in[v->body - 1] : NULL;
                int32_t fsum = fl + fr;
                int32_t rg = rs ? (int32_t)(((int64_t)fsum * LA_GM_OUT_GAIN_Q8 * rs) >> 13) : 0;
                int32_t cg = cs ? (int32_t)(((int64_t)fsum * LA_GM_OUT_GAIN_Q8 * cs) >> 13) : 0;
                int32_t bg = bl ? (int32_t)(((int64_t)fsum * bl) >> 4) : 0;
#ifdef __PI32V2__
                __asm__("" : "+r"(fl), "+r"(fr), "+r"(rg), "+r"(cg), "+r"(bg));
#endif
                if (summed) {
                    for (uint32_t i = 0; i < LA_BLOCK; i++) {
                        int32_t x = a[i];
                        bus[2 * i]     += (int32_t)(((int64_t)x * fl) >> 12);
                        bus[2 * i + 1] += (int32_t)(((int64_t)x * fr) >> 12);
                    }
                } else {
                    for (uint32_t i = 0; i < LA_BLOCK; i++) {
                        int32_t x = a[i] + b[i];
                        bus[2 * i]     += (int32_t)(((int64_t)x * fl) >> 12);
                        bus[2 * i + 1] += (int32_t)(((int64_t)x * fr) >> 12);
                        a[i] = x;
                    }
                }
                if (bin) for (uint32_t i = 0; i < LA_BLOCK; i++) bin[i] += (int32_t)(((int64_t)a[i] * bg) >> 12);
                if (rg)  for (uint32_t i = 0; i < LA_BLOCK; i++) acc->sc_rev[i] += (int32_t)(((int64_t)a[i] * rg) >> 12);
                if (cg)  for (uint32_t i = 0; i < LA_BLOCK; i++) acc->sc_cho[i] += (int32_t)(((int64_t)a[i] * cg) >> 12);
                {
                    uint32_t apk = 0;
                    for (uint32_t i = 0; i < LA_BLOCK; i += 8) {
                        uint32_t ax = (uint32_t)(a[i] < 0 ? -a[i] : a[i]);
                        if (ax > apk) apk = ax;
                    }
                    uint32_t fl_a = (uint32_t)(fl < 0 ? -fl : fl);
                    uint32_t fr_a = (uint32_t)(fr < 0 ? -fr : fr);
                    uint32_t fm = fl_a > fr_a ? fl_a : fr_a;
                    if (apk > 65535u) apk = 65535u;
                    if (fm > 262143u) fm = 262143u;
                    uint32_t mpk = ((apk >> 2) * (fm >> 2)) >> 8;
                    v->meter = (uint16_t)(mpk > 65535u ? 65535u : mpk);
                }
                (void)rev; (void)bus_rd;
                return;
            }
#endif
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t x = summed ? a[i] : (a[i] + b[i]);
                left[i]  += sign * ((x * gl) >> 13);
                right[i] += sign * ((x * gr) >> 13);
            }
        } else if (mode == LA_PAIR_RING_P1) {
            if (fv1) la_partial_formant(p1, a);
            if (fv2) la_partial_formant(p2, b);
            if (dcb1) la_partial_dc_block(p1, a, p1->dcb_A0, p1->dcb_A1);
            if (dcb2) la_partial_dc_block(p2, b, p2->dcb_A0, p2->dcb_A1);
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t x = a[i] + ((fold14(a[i]) * fold14(b[i])) >> 13);
                left[i]  += sign * ((x * gl) >> 13);
                right[i] += sign * ((x * gr) >> 13);
            }
        } else {
            if (fv1) la_partial_formant(p1, a);
            if (fv2) la_partial_formant(p2, b);
            if (dcb1) la_partial_dc_block(p1, a, p1->dcb_A0, p1->dcb_A1);
            if (dcb2) la_partial_dc_block(p2, b, p2->dcb_A0, p2->dcb_A1);
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t x = (fold14(a[i]) * fold14(b[i])) >> 13;
                left[i]  += sign * ((x * gl) >> 13);
                right[i] += sign * ((x * gr) >> 13);
            }
        }
    }
    if (!any) { v->dead = 1; return; }
    if (v->hyb) {
        /* GM hybrid: SC-55 volume law (square-law CC7 x CC11 x master) and
         * SC-55 effect sends (post-TVA, mono, as the SC voices) */
        int64_t pg64 = gm_part_gain(v, p, v->drum_level);
        pg64 = (pg64 * v->hyb_gain_q12) >> 12;
        if (v->comp_tgt != 4096) pg64 = (pg64 * shed_comp(v)) >> 12;      /* (a partial shed) */
        int32_t pg = (int32_t)pg64;
#ifdef __PI32V2__
        __asm__("" : "+r"(pg));
#endif
        int32_t rs = (p->cc91 * v->sc_rev) / 127, cs = (p->cc93 * v->sc_cho) / 127;
        if (v->drive) {
            /* overdrive, as a pedal into an amp: a 600 Hz high-pass (the clipping
             * then makes mid harmonics, not mud), soft clip y = u C / (C + |u|) at
             * x4 / x16 / x64, a four-pole cabinet low-pass (a guitar cabinet falls
             * steeply above it) and a two-pole high-pass. The pre-clip high-pass,
             * the cabinet corner and the post high-pass come from partial 1's TVF
             * bias point and level and TVF envelope time keyfollow, the clip
             * shape from its PW velocity byte (all unused by string partials). */
            int32_t sh = 2 * v->drive;
            int32_t khp = v->drv_khp, kcab = v->drv_kcab;
            /* the release after the drive (a 20 ms fade): before it, the clip held the
             * output near full until the input fell 30 dB, then it collapsed (Doom's
             * 46 ms chugs clicked); an SC-55 sample has its distortion inside */
            int32_t g0 = v->drv_rel, g1 = g0;
            if (!v->held && !v->sustained) g1 = (int32_t)(((int64_t)g0 * 31130) >> 15);   /* e^(-32 / 640) per block */
            v->drv_rel = g1;
            uint32_t n0 = v->drv_n;
            /* Mono amp/pedal before stereo pan: halves overdrive CPU on panned guitars. */
            int32_t gl = pan_g(pan), gr = pan_g(14u - pan);
            int32_t h = v->drv_s[0], xp = v->drv_s[1];
            int32_t s1 = v->drv_s[2], s2 = v->drv_s[3], s3 = v->drv_s[4], s4 = v->drv_s[5];
            int32_t p1s = v->drv_s[6], p2s = v->drv_s[7];
            int32_t kpost = v->drv_kpost, pres = v->drv_pres_q8;
            int32_t sv_lo = v->drv_sv[0], sv_bd = v->drv_sv[1];
            int32_t pv_lo = v->drv_pv[0], pv_bd = v->drv_pv[1];
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t m_in = (left[i] + right[i]) >> 1;
                h += (int32_t)(((int64_t)(m_in - h) * khp) >> 15);
                int32_t in = m_in - h;
                /* 2x oversampled cubic clip (linear interpolation in, mean out) */
                int32_t y = 0;
                for (int k = 1; k <= 2; k++) {
                    int32_t u = (xp + ((in - xp) * k) / 2) * (1 << sh);
                    int32_t xq = u > 8192 ? 8192 : u < -8192 ? -8192 : u;
                    y += (3 * xq) / 2 - (xq * xq / 8192 * xq / 8192) / 2;
                }
                y /= 2;
                xp = in;
                s1 += ((y - s1) * kcab) >> 15;
                s2 += ((s1 - s2) * kcab) >> 15;
                s3 += ((s2 - s3) * kcab) >> 15;
                s4 += ((s3 - s4) * kcab) >> 15;
                int32_t x;
                if (kpost) {
                    p1s += ((s4 - p1s) * kpost) >> 15;
                    int32_t hp1 = s4 - p1s;
                    p2s += ((hp1 - p2s) * kpost) >> 15;
                    x = hp1 - p2s;
                } else {
                    x = s4;
                }
                if (v->drv_hard & 2) {
                    int32_t hi = x - sv_lo - sv_bd;
                    sv_bd += (hi * 3537) >> 15;
                    sv_lo += (sv_bd * 3537) >> 15;
                    x -= sv_bd / 2;
                }
                if (pres) {
                    int32_t hi = x - pv_lo - pv_bd;
                    pv_bd += (hi * 12785) >> 15;
                    pv_lo += (pv_bd * 12785) >> 15;
                    x += (pv_bd * pres) >> 8;
                }
                int32_t g = g0 + ((g1 - g0) * (int32_t)i) / (int32_t)LA_BLOCK;
                if (n0 + i < 48)
                    g = (g * (int32_t)(n0 + i)) / 48;
                x = (int32_t)(((int64_t)x * g) >> 15);
                left[i]  = (x * gl) >> 12;
                right[i] = (x * gr) >> 12;
            }
            v->drv_s[0] = h; v->drv_s[1] = xp;
            v->drv_s[2] = s1; v->drv_s[3] = s2; v->drv_s[4] = s3; v->drv_s[5] = s4;
            v->drv_s[6] = p1s; v->drv_s[7] = p2s;
            v->drv_sv[0] = sv_lo; v->drv_sv[1] = sv_bd;
            v->drv_pv[0] = pv_lo; v->drv_pv[1] = pv_bd;
            v->drv_n = n0 + LA_BLOCK;
        }
        if (v->lc_k) {
            /* the record's low cut (tools/gm_lowcut.py): the SC-55's low reeds and brass radiate
             * little fundamental; two one-pole high-passes, 12 dB/octave, before the sends */
            int32_t k = v->lc_k;
            for (int ch = 0; ch < 2; ch++) {
                int32_t *x = ch ? right : left, *s1 = &v->lc_s[2 * ch], *s2 = &v->lc_s[2 * ch + 1];
                for (uint32_t i = 0; i < LA_BLOCK; i++) {
                    int32_t u = x[i] * 256;
                    *s1 += (int32_t)(((int64_t)(u - *s1) * k) >> 15);
                    u -= *s1;
                    *s2 += (int32_t)(((int64_t)(u - *s2) * k) >> 15);
                    x[i] = (u - *s2) / 256;
                }
            }
        }
        uint32_t lv = 0;
        int32_t sum_lr[LA_BLOCK];
        if (!v->trem_k) {
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t l = (int32_t)(((int64_t)left[i] * pg) >> (15 - LA_GM_EXTRA_BITS));
                int32_t r = (int32_t)(((int64_t)right[i] * pg) >> (15 - LA_GM_EXTRA_BITS));
                bus[2 * i] += l; bus[2 * i + 1] += r;
#if LA_GM_SHED_RATIO
                lv += (uint32_t)(l < 0 ? -l : l) + (uint32_t)(r < 0 ? -r : r);
#endif
                sum_lr[i] = l + r;
            }
        } else {
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t l = (int32_t)(((int64_t)left[i] * pg) >> (15 - LA_GM_EXTRA_BITS));
                int32_t r = (int32_t)(((int64_t)right[i] * pg) >> (15 - LA_GM_EXTRA_BITS));
                /* triangle 0..1 (Q15) from the phase: gain 1 - k x tri */
                uint32_t ph = v->trem_ph += v->trem_inc;
                int32_t tri = (int32_t)((ph < 0x80000000u ? ph : ~ph) >> 16);       /* 0..32767 */
                int32_t g = 32768 - (int32_t)(((int64_t)v->trem_k * tri) >> 15);
                l = (int32_t)(((int64_t)l * g) >> 15);
                r = (int32_t)(((int64_t)r * g) >> 15);
                bus[2 * i] += l; bus[2 * i + 1] += r;
#if LA_GM_SHED_RATIO
                lv += (uint32_t)(l < 0 ? -l : l) + (uint32_t)(r < 0 ? -r : r);
#endif
                sum_lr[i] = l + r;
            }
        }
        if (v->body) {
            int32_t *bin = acc->body_in[v->body - 1];
            int32_t bl = v->body_lvl;
            for (uint32_t i = 0; i < LA_BLOCK; i++)
                bin[i] += (sum_lr[i] * bl) >> 4;
        }
        /* the send: the voice at its pan-centre level, as the SC-55-style voices send mono x the pan
         * table's centre (-3 dB): l + r of a centred voice is mono x 2 x 0.707, so (l + r) / 2;
         * saturated once at 20 bits */
        if (rs && cs) {
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t s = sum_lr[i];
                int32_t v20 = ((uint32_t)s + (1u << 22) < (1u << 23))
                            ? sat20_32(((s * LA_GM_OUT_GAIN_Q8) >> 6) >> 1)
                            : sat20(((int64_t)s * LA_GM_OUT_GAIN_Q8 >> 6) >> 1);
                int32_t mr = la_sc_p(v20, rs); acc->sc_rev[i] += (mr >> 1) + (mr & 1);
                int32_t mc = la_sc_p(v20, cs); acc->sc_cho[i] += (mc >> 1) + (mc & 1);
            }
        } else if (rs) {
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t s = sum_lr[i];
                int32_t v20 = ((uint32_t)s + (1u << 22) < (1u << 23))
                            ? sat20_32(((s * LA_GM_OUT_GAIN_Q8) >> 6) >> 1)
                            : sat20(((int64_t)s * LA_GM_OUT_GAIN_Q8 >> 6) >> 1);
                int32_t mr = la_sc_p(v20, rs); acc->sc_rev[i] += (mr >> 1) + (mr & 1);
            }
        } else if (cs) {
            for (uint32_t i = 0; i < LA_BLOCK; i++) {
                int32_t s = sum_lr[i];
                int32_t v20 = ((uint32_t)s + (1u << 22) < (1u << 23))
                            ? sat20_32(((s * LA_GM_OUT_GAIN_Q8) >> 6) >> 1)
                            : sat20(((int64_t)s * LA_GM_OUT_GAIN_Q8 >> 6) >> 1);
                int32_t mc = la_sc_p(v20, cs); acc->sc_cho[i] += (mc >> 1) + (mc & 1);
            }
        }
#if LA_GM_SHED_RATIO
        v->lvl = (uint32_t)((int32_t)v->lvl + (((int32_t)lv - (int32_t)v->lvl) >> 2));
#else
        (void)lv;
#endif
        {
            uint32_t mpk = 0;
            for (uint32_t i = 0; i < LA_BLOCK; i += 8) {
                uint32_t ax = (uint32_t)(sum_lr[i] < 0 ? -sum_lr[i] : sum_lr[i]) >> 1;
                if (ax > mpk) mpk = ax;
            }
            v->meter = (uint16_t)(mpk > 65535u ? 65535u : mpk);
        }
        (void)rev; (void)bus_rd;
        return;
    }
    /* partials on the reverb bus are heard dry too; they feed the reverb after pan */
    int32_t *dry = (g_mode != LA_MODE_GM && v->rev_on) ? bus_rd : bus;
    for (uint32_t i = 0; i < LA_BLOCK; i++) {
        dry[2 * i]     += left[i];
        dry[2 * i + 1] += right[i];
    }
    int32_t send = g_mode == LA_MODE_GM ? p->rev_send : (v->rev_on ? 32767 : 0);
    if (send == 32767) {
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            rev[2 * i]     += left[i];
            rev[2 * i + 1] += right[i];
        }
    } else if (send) {
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            rev[2 * i]     += (left[i] * send) >> 15;
            rev[2 * i + 1] += (right[i] * send) >> 15;
        }
    }
    {
        uint32_t mpk = peak4_lr(left, right) << 2;
        v->meter = (uint16_t)(mpk > 65535u ? 65535u : mpk);
    }
}

/* 1st-gen DAC (spec 2.11): the 16-bit sum is shifted left by one keeping the
 * sign; bit 14 is lost, so sums beyond +-16383 wrap. */
static inline int32_t dac_gen1(int32_t sum)
{
    uint16_t s = (uint16_t)sum;                                     /* 16-bit buffer wraps */
    return (int16_t)((s & 0x8000u) | ((uint16_t)(s << 1) & 0x7FFEu));
}

static void render_voice_to(la_voice_t *v, la_mix_acc_t *acc, uint8_t worker)
{
    if (!g_dbg_solo) { voice_render_block(v, acc, acc->bus, worker); return; }
    int32_t t[2 * LA_BLOCK];                                       /* debug solo: the mix as usual, the */
    memset(t, 0, sizeof t);                                        /* soloed parts copied aside */
    uint8_t part = v->part;
    voice_render_block(v, acc, t, worker);
    for (uint32_t k = 0; k < 2 * LA_BLOCK; k++) {
        acc->bus[k] += t[k];
        if (g_dbg_solo >> part & 1) acc->solo[k] += t[k];
    }
}

static void acc_clear(la_mix_acc_t *acc)
{
    memset(acc->bus, 0, sizeof acc->bus);
    if (g_mode == LA_MODE_GM) {
        memset(acc->sc_rev, 0, sizeof acc->sc_rev);
        memset(acc->sc_cho, 0, sizeof acc->sc_cho);
        memset(acc->body_in, 0, sizeof acc->body_in);
    } else {
        memset(acc->bus_rd, 0, sizeof acc->bus_rd);
        memset(acc->rev, 0, sizeof acc->rev);
    }
    if (g_dbg_solo) memset(acc->solo, 0, sizeof acc->solo);
}

static void acc_merge(la_mix_acc_t *dst, const la_mix_acc_t *src)
{
    for (uint32_t i = 0; i < 2 * LA_BLOCK; i++) dst->bus[i] += src->bus[i];
    if (g_mode == LA_MODE_GM) {
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            dst->sc_rev[i] += src->sc_rev[i];
            dst->sc_cho[i] += src->sc_cho[i];
        }
        for (int k = 0; k < LA_BODY_TYPES; k++)
            for (uint32_t i = 0; i < LA_BLOCK; i++)
                dst->body_in[k][i] += src->body_in[k][i];
    } else {
        for (uint32_t i = 0; i < 2 * LA_BLOCK; i++) {
            dst->bus_rd[i] += src->bus_rd[i];
            dst->rev[i]    += src->rev[i];
        }
    }
    if (g_dbg_solo)
        for (uint32_t i = 0; i < 2 * LA_BLOCK; i++) dst->solo[i] += src->solo[i];
}

static void la_worker_entry(uint32_t arg)
{
    /* arg carries g_c1_n through the caller's checksummed dispatch mailbox
     * (protects against AC7911B CPU1 shared-RAM misreads spinning past g_c1_list). */
    if (arg > LA_PARTIALS) return;
    acc_clear(&g_acc[1]);
    for (uint32_t k = 0; k < arg; k++) {
        uint8_t vi = g_c1_list[k];
        if (vi < LA_PARTIALS)
            render_voice_to(&g_voice[vi], &g_acc[1], 1);
    }
}

static uint32_t voice_work_weight(const la_voice_t *v)
{
    uint32_t w = v->cost ? v->cost : voice_partials(v) * 200u;
    for (int k = 0; k < 4; k++) {
        const la_partial_t *pa = v->partial[k];
        if (!pa || !pa->alive) continue;
        if (v->hyb && !pa->is_sc && pa->c.type == LA_PT_STRING && !pa->str_init)
            w += 2500u;                                          /* cold string_strike_level() */
#if LA_QX_PLAYBACK
        const la_qx_rd_t *r = pa->is_sc ? (pa->sc.qx_on ? pa->sc.qx : NULL)
                                        : (pa->qx_on ? pa->qx : NULL);
        if (r && la_qx_rd_decoding(r)) {
            uint32_t inc = pa->is_sc ? pa->sc.inc : pa->pcm_inc;
            uint32_t rate = inc < (32u << 16) ? inc : (32u << 16);
            w += LA_QX_READ_CYCLES + ((LA_QX_DEC_CYCLES * rate) >> 16);
        }
#endif
    }
    return w;
}

static int voice_qx_prepare_pre(la_voice_t *v)
{
    int needs_fill = 0;
    for (int k = 0; k < 4; k++) {
        la_partial_t *pa = v->partial[k];
        if (!pa || !pa->alive) continue;
        if (pa->is_sc) {
            la_sc_qx_prepare(&pa->sc, g_bank);
            if (pa->sc.qx_on && pa->sc.qx) {
                pa->sc.qx->lc_readonly = 0;
                uint32_t adv = pa->sc.inc ? LA_BLOCK * ((pa->sc.inc >> 16) + 1u) : 0u;
                if (la_qx_rd_needs_fill(pa->sc.qx, adv)) needs_fill = 1;
            }
        } else {
            la_partial_qx_prepare(pa, g_bank);
            if (pa->qx_on && pa->qx) {
                pa->qx->lc_readonly = 0;
                uint32_t adv = pa->pcm_inc ? LA_BLOCK * ((pa->pcm_inc >> 16) + 1u) : 0u;
                if (la_qx_rd_needs_fill(pa->qx, adv)) needs_fill = 1;
            }
        }
    }
    return needs_fill;
}

static void voice_qx_set_ro(la_voice_t *v, uint8_t ro)
{
    for (int k = 0; k < 4; k++) {
        la_partial_t *pa = v->partial[k];
        if (!pa || !pa->alive) continue;
        if (pa->is_sc) { if (pa->sc.qx_on && pa->sc.qx) pa->sc.qx->lc_readonly = ro; }
        else           { if (pa->qx_on && pa->qx) pa->qx->lc_readonly = ro; }
    }
}

static void voice_qx_post_c1(la_voice_t *v)
{
    for (int k = 0; k < 4; k++) {
        la_partial_t *pa = v->partial[k];
        if (!pa || !pa->alive) continue;
        la_qx_rd_t *r = pa->is_sc ? (pa->sc.qx_on ? pa->sc.qx : NULL)
                                  : (pa->qx_on ? pa->qx : NULL);
        if (!r) continue;
        if (r->lc_readonly == 2) la_qx_rd_try_attach(r);
        r->lc_readonly = 0;
    }
}

static uint32_t pipe_fx_weight(const la_mix_acc_t *acc, uint8_t mode)
{
    if (mode == LA_MODE_GM) {
        /* Fitted to FM-1 hardware + fm1-emu (Soak 4 calibration):
         * SC-55 reverb+output ~1150, chorus +260, each active body resonator +850. */
        uint32_t w = 1150u;
        if (g_scfx.cho_idle < LA_SC_FX_RAM || g_scfx.cho_in != 0) w += 260u;
        for (int k = 0; k < LA_BODY_TYPES; k++) {
            int active = g_body[k].live > 0;
            if (!active) {
                for (uint32_t i = 0; i < LA_BLOCK; i++)
                    if (acc->body_in[k][i]) { active = 1; break; }
            }
            if (active) w += 850u;
        }
        return w;
    }
    /* MT-32: measured ~8.3% at p=0 (~700 cyc/samp for reverb+DAC+FIR, minus ~150 Core 1 overhead). */
    if (g_reverb.off || !g_reverb.d) return 200u;
    return g_reverb.mode == 3 ? 350u : 550u;
}

static void render_fx_out(la_mix_acc_t *acc, uint8_t mode, int voices, uint16_t solo, int16_t *out)
{
    int32_t *bus = acc->bus;
    if (mode == LA_MODE_GM) {
        for (int k = 0; k < LA_BODY_TYPES; k++)
            la_body_process(&g_body[k], k + 1, acc->body_in[k], bus, LA_BLOCK);
        if (solo) {                                             /* debug solo: dry, after the mix level */
            memcpy(bus, acc->solo, sizeof acc->bus);
            memset(acc->sc_rev, 0, sizeof acc->sc_rev);
            memset(acc->sc_cho, 0, sizeof acc->sc_cho);
        }
        /* GM/GS: 20-bit mix, SC-55 effects. Raw (reference) output: dither
         * while voices sound (the chip's -91..-94 dBFS per octave floor,
         * exact zero in silence), >> 4 to 16 bits. Listening output: the
         * boost and soft clip on the 20-bit mix, without the chip's floor. */
        int32_t dry20[2 * LA_BLOCK], rsend[LA_BLOCK], csend[LA_BLOCK];
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            dry20[2 * i]     = gm_to20(bus[2 * i]);
            dry20[2 * i + 1] = gm_to20(bus[2 * i + 1]);
            rsend[i] = sat20_32(acc->sc_rev[i]);
            csend[i] = sat20_32(acc->sc_cho[i]);
        }
        la_sc_fx_block(&g_scfx, rsend, csend, dry20, LA_BLOCK);
        for (uint32_t i = 0; i < LA_BLOCK; i++) {
            int32_t l = dry20[2 * i], r = dry20[2 * i + 1];
            if (voices) {
                l = sat20_32(l + gm_dither());                 /* (l, r: 20-bit) */
                r = sat20_32(r + gm_dither());
            }
            int32_t xo[2] = { l, r };
            for (int ch = 0; ch < 2; ch++) {
                int32_t x = g_gm_raw ? xo[ch] >> 4 : gm_soft_clip(xo[ch]);
                x *= 1 << 10;
                int32_t y = x - g_dc_x[ch] + (g_dc_y[ch] - (g_dc_y[ch] >> 10));
                g_dc_x[ch] = x;
                g_dc_y[ch] = y;
                out[2 * i + ch] = (int16_t)la_sat16(y >> 10);
            }
        }
        return;
    }
    int32_t wet[2 * LA_BLOCK];
    int32_t *bus_rd = acc->bus_rd;
    la_reverb_process(&g_reverb, acc->rev, wet);
    /* non-reverb dry, reverb-bus dry and wet each pass the DAC stage and are
     * summed in the analogue domain; DC blocker (about 5 Hz), saturation */
    for (uint32_t i = 0; i < LA_BLOCK; i++) {
        for (int ch = 0; ch < 2; ch++) {
            int32_t x = dac_gen1(bus[2 * i + ch]) + dac_gen1(bus_rd[2 * i + ch]) + dac_gen1(wet[2 * i + ch]);
            if (g_analog_on) {
                int32_t *hst = g_analog_hist[ch];
                uint32_t n = g_analog_pos;
                hst[n & 15u] = x;
                int32_t s = 0;
                for (uint32_t k = 0; k < 9; k++) s += hst[(n - k) & 15u] * g_analog_fir[k];
                x = s >> 14;
            }
            x *= 1 << 10;
            int32_t y = x - g_dc_x[ch] + (g_dc_y[ch] - (g_dc_y[ch] >> 10));
            g_dc_x[ch] = x;
            g_dc_y[ch] = y;
            out[2 * i + ch] = (int16_t)la_sat16(y >> 10);
        }
        if (g_analog_on) g_analog_pos++;
    }
}

void la_render(int16_t *out, uint32_t frames)
{
    for (uint32_t f = 0; f < frames; f += LA_BLOCK) {
        g_blocks++;
        if (g_stall >= 0 && !g_voice[g_stall].active) { g_stall = -1; queue_drain(); }
        if (g_stall == -2 && (g_free_n >= g_stall_free || ++g_stall_blocks > 4)) { g_stall = -1; queue_drain(); }   /* (shed slots: after their fades) */
        for (uint32_t i = 0; i < LA_PARTIALS; i++) {
            la_voice_t *v = &g_voice[i];
            if (v->off_pending && (!v->active || v->held || g_blocks - v->t0 >= v->off_at)) {
                v->off_pending = 0;
                if (v->active && !v->held) voice_release(v, 1);
            }
        }
        int use_pipe = g_fx_pipe && g_worker_dispatch && g_worker_wait;
        la_mix_acc_t *cur_acc = &g_acc[g_acc_cur];
        int fx_done = 0;
        acc_clear(cur_acc);
        if (g_worker_dispatch && g_worker_wait) {
            /* Pre-start lazy QOAX readers in deterministic voice order on Core 0 and
             * bin-pack active voices (two-pass heavy-first). When 1-ms FX pipelining
             * is active, seed Core 0's weight with the pending FX stage so Core 1 takes
             * a larger voice share while Core 0 runs previous-block FX + its voices. */
            uint8_t c0_list[LA_PARTIALS];
            uint32_t c0_n = 0, w1 = 0;
            uint32_t w0 = (use_pipe && g_pipe_valid) ? pipe_fx_weight(&g_acc[g_acc_cur ^ 2u], g_pipe_mode) : 0u;
            g_c1_n = 0;
            uint32_t weights[LA_PARTIALS];
            uint8_t pin_c0[LA_PARTIALS];
            for (uint32_t i = 0; i < LA_PARTIALS; i++) {
                if (g_voice[i].active) {
                    pin_c0[i] = (uint8_t)voice_qx_prepare_pre(&g_voice[i]);
                    weights[i] = voice_work_weight(&g_voice[i]);
                } else {
                    pin_c0[i] = 0;
                    weights[i] = 0;
                }
            }
            for (uint32_t i = 0; i < LA_PARTIALS; i++) {
                if (pin_c0[i]) { c0_list[c0_n++] = (uint8_t)i; w0 += weights[i]; }
            }
            for (int pass = 0; pass < 2; pass++) {
                for (uint32_t i = 0; i < LA_PARTIALS; i++) {
                    uint32_t w = weights[i];
                    if (!w || pin_c0[i]) continue;
                    if (pass == 0 ? (w < 1000u) : (w >= 1000u)) continue;
                    if (w0 <= w1) { c0_list[c0_n++] = (uint8_t)i; w0 += w; }
                    else          { g_c1_list[g_c1_n++] = (uint8_t)i; w1 += w; }
                }
            }
            if (g_c1_n > 0) {
                for (uint32_t k = 0; k < g_c1_n; k++) voice_qx_set_ro(&g_voice[g_c1_list[k]], 1);
                if (g_worker_dispatch(la_worker_entry, g_c1_n, g_worker_ctx)) {
                    if (use_pipe) {
                        if (g_pipe_valid)
                            render_fx_out(&g_acc[g_acc_cur ^ 2u], g_pipe_mode, g_pipe_voices, g_pipe_solo, out + 2 * f);
                        else
                            memset(out + 2 * f, 0, 2 * LA_BLOCK * sizeof(int16_t));
                        fx_done = 1;
                    }
                    for (uint32_t k = 0; k < c0_n; k++)
                        render_voice_to(&g_voice[c0_list[k]], cur_acc, 0);
                    if (g_worker_wait(g_worker_ctx) == 0) {
                        for (uint32_t k = 0; k < g_c1_n; k++)
                            voice_qx_post_c1(&g_voice[g_c1_list[k]]);
                        acc_merge(cur_acc, &g_acc[1]);
                    } else {
                        for (uint32_t k = 0; k < g_c1_n; k++)
                            voice_qx_set_ro(&g_voice[g_c1_list[k]], 0);
                    }
                } else {
                    /* Worker unavailable/retired: render second half inline (bit-exact). */
                    for (uint32_t k = 0; k < g_c1_n; k++) voice_qx_set_ro(&g_voice[g_c1_list[k]], 0);
                    for (uint32_t i = 0; i < LA_PARTIALS; i++)
                        if (g_voice[i].active) render_voice_to(&g_voice[i], cur_acc, 0);
                }
            } else {
                for (uint32_t k = 0; k < c0_n; k++)
                    render_voice_to(&g_voice[c0_list[k]], cur_acc, 0);
            }
        } else {
            for (uint32_t i = 0; i < LA_PARTIALS; i++)
                if (g_voice[i].active) render_voice_to(&g_voice[i], cur_acc, 0);
        }
        /* Deterministic post-pass cleanup on Core 0 (preserves exact free-stack order). */
        uint32_t part_pk[LA_PARTS];
        memset(part_pk, 0, sizeof part_pk);
        for (uint32_t i = 0; i < LA_PARTIALS; i++) {
            la_voice_t *v = &g_voice[i];
            if (!v->active) continue;
            if (v->dead) voice_free(v);
            else {
                part_pk[v->part] += v->meter;
                if (v->sc || v->hyb) shed_release(v);
            }
        }
        for (uint32_t p = 0; p < LA_PARTS; p++) {
            uint8_t lvl = meter_log_u8(part_pk[p]);
            uint8_t cur = g_part_lvl[p];
            if (lvl >= cur) g_part_lvl[p] = lvl;
            else if (cur > 0) g_part_lvl[p] = (uint8_t)(cur - 1u > lvl ? cur - 1u : lvl);
        }
        int32_t *bus = cur_acc->bus;
        if (g_gm_cpu_budget && g_mode == LA_MODE_GM) {
            dec_cost_update();                                     /* (the new notes' readers have started) */
            uint32_t m = 0;                                        /* the mix's level, held ~30 ms (shedding) */
            for (uint32_t i = 0; i < 2 * LA_BLOCK; i++) m += (uint32_t)(bus[i] < 0 ? -bus[i] : bus[i]);
            g_mix_lvl = m > g_mix_lvl - (g_mix_lvl >> 5) ? m : g_mix_lvl - (g_mix_lvl >> 5);
        }
        int voices = 0;
        for (uint32_t v = 0; v < LA_PARTIALS && !voices && g_gm_raw; v++) voices = g_voice[v].active;
        if (use_pipe) {
            if (!fx_done) {
                if (g_pipe_valid)
                    render_fx_out(&g_acc[g_acc_cur ^ 2u], g_pipe_mode, g_pipe_voices, g_pipe_solo, out + 2 * f);
                else
                    memset(out + 2 * f, 0, 2 * LA_BLOCK * sizeof(int16_t));
            }
            g_pipe_mode = g_mode;
            g_pipe_voices = (uint8_t)voices;
            g_pipe_solo = g_dbg_solo;
            g_pipe_valid = 1;
            g_acc_cur ^= 2u;
        } else {
            g_pipe_valid = 0;
            render_fx_out(cur_acc, g_mode, voices, g_dbg_solo, out + 2 * f);
        }
    }
}
