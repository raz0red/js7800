/* Public engine API. The only header a platform layer needs. */
#ifndef LA_H
#define LA_H

#include <stddef.h>
#include <stdint.h>
#include "la_config.h"
#include "la_bank.h"

#define LA_PARTS        16         /* MT-32 mode uses 0..8 (8 = rhythm); GM mode uses all 16 */
#define LA_RHYTHM_PART  8          /* MT-32 rhythm part index */
#define LA_MT32_PARTS   9
#define LA_RHYTHM_KEYS  85         /* MIDI notes 24..108 */
#define LA_MEM_TIMBRES  64
#define LA_PATCHES      128
#define LA_PRESETS      128
#define LA_RHYTHM_TIMBRES 30

void la_init(void);

/* Operating mode: how channels, programs and drums are interpreted. The mode
 * also switches on SysEx (GM System On, GS Reset and SC-55 display select GM;
 * MT-32 data selects MT-32) unless locked via la_set_mode_lock(1). */
enum { LA_MODE_MT32 = 0, LA_MODE_GM = 1 };
void    la_set_mode(uint8_t mode);
uint8_t la_get_mode(void);
void    la_set_mode_lock(int locked);
int     la_get_mode_lock(void);

/* Feed a raw MIDI byte stream (running status, interleaved real-time, SysEx). */
void la_midi_byte(uint8_t b);

/* Feed one complete, pre-framed MIDI message (status byte first). */
void la_midi_event(const uint8_t *msg, size_t len);

/* Render interleaved stereo int16 frames. frames must be a multiple of LA_BLOCK. */
void la_render(int16_t *stereo, uint32_t frames);

/* Optional dual-core worker hook (M8): when set, la_render() splits active
 * voices into two balanced halves and calls dispatch(fn, arg, ctx) to run the
 * second half concurrently while the caller renders the first half, then calls
 * wait(ctx) before summing and running effects.
 *   dispatch() -> 1 if the worker accepted the job (wait() will be called),
 *                 0 to run the second half inline on the calling core (bit-exact).
 *   wait()     -> 0 on normal completion (outputs summed bit-exactly),
 *                 non-zero if the worker retired/dropped the job (second half
 *                 accumulator discarded; subsequent blocks fall back cleanly).
 * Pass dispatch == NULL to disable splitting (default). */
typedef void (*la_worker_fn)(uint32_t arg);
typedef int  (*la_dispatch_fn)(la_worker_fn fn, uint32_t arg, void *ctx);
typedef int  (*la_wait_fn)(void *ctx);
void la_set_worker(la_dispatch_fn dispatch, la_wait_fn wait, void *ctx);
/* Optional 1-block (1 ms) FX pipeline for dual-core overlap: when enabled with
 * a worker hook, Core 0 runs the previous block's effects/output concurrently
 * with Core 1's voice half (asymmetric split). Default 0 (synchronous FX). */
void la_set_fx_pipeline(int on);

/* ---- Output ring buffer & latency mode (M8) ----
 * Lock-free SPSC stereo ring buffer (LA_OUT_MAX_MS = 64 ms / 8 KB static RAM)
 * decoupling 1 ms la_render() blocks from DMA/audio callbacks. Changing latency
 * adjusts only the target fill level (no audio clicks, no synthesis/polyphony
 * changes). la_init() clears the ring and selects LA_LATENCY_PLAYBACK (64 ms). */
enum {
    LA_LATENCY_LOW      = 0,  /* 12 ms: live MIDI playing */
    LA_LATENCY_PLAYBACK = 1   /* 64 ms: MIDI file / DOSBox playback (default) */
};

typedef struct {
    uint32_t target_frames;   /* configured target fill (frames) */
    uint32_t fill_frames;     /* current buffered frames */
    uint32_t min_fill_frames; /* lowest buffered level observed after consumer pulls */
    uint32_t underruns;       /* consumer reads that ran short (zero-filled) */
    uint32_t blocks_rendered; /* LA_BLOCK chunks rendered into the ring */
} la_out_stats_t;

void     la_out_reset(void);                  /* clear ring & stats; keeps latency setting */
void     la_out_set_latency(uint8_t mode);    /* LA_LATENCY_LOW (12 ms) or LA_LATENCY_PLAYBACK (64 ms) */
uint8_t  la_out_get_latency(void);
void     la_out_set_target_ms(uint32_t ms);   /* custom target clamped to [LA_OUT_MIN_MS, LA_OUT_MAX_MS] */
uint32_t la_out_get_target_ms(void);

/* Producer (audio render loop): check if another 1 ms LA_BLOCK is needed, or
 * render up to max_blocks (0 = fill to target) directly into the ring. */
int      la_out_need_block(void);
uint32_t la_out_pump(uint32_t max_blocks);
uint32_t la_out_prefill(void);

/* Consumer (DMA ISR / audio callback): copy up to `frames` stereo int16 frames
 * out of the ring. Short reads zero-fill the tail and increment underruns.
 * Returns the number of frames copied from the ring (< frames on underrun). */
uint32_t la_out_read(int16_t *stereo, uint32_t frames);

/* Firmware UI helper: 1 when buffered audio is below 50% of target fill,
 * signalling the UI loop to defer non-essential screen redraws. */
int      la_out_ui_throttle(void);

void     la_out_stats(la_out_stats_t *out);
void     la_out_stats_reset(void);            /* reset min_fill_frames & underruns */

/* PCM wave bank; NULL makes PCM partials silent. */
void la_set_bank(const la_bank_t *bank);
/* Analogue output stage emulation (treble lift of the 1st-gen DAC filter); on by default. */
void la_set_analog_output(int on);
/* GM/GS output: 0 (default) = listening: boost and soft saturation x/(1+|x|)
 * on the 20-bit mix, no chip noise floor; 1 = raw SC-55 output (level, 16-bit
 * truncation and the chip's active-voice noise floor) for calibration. */
void la_set_gm_output_raw(int raw);
/* GM hybrid (proof of concept, ADR pending): programs with on[program] != 0
 * play the 246-byte LA timbre timbres + program x 246 (MT-32 PCM slots)
 * instead of the SC-55-style voice, with level_att[program] (log units) as
 * a level offset; NULL turns it off. The tables must outlive their use. */
/* on[prog]: bit 0 = play the timbre; bit 1 = its PCM partials pass through
 * their TVF cutoff (a 12 dB/octave low-pass; the MT-32 leaves PCM unfiltered);
 * bits 2..5 = partials 1..4, when synth, play as struck strings (ADR-0008);
 * bits 6..7 = overdrive 0..3 (high-pass 600 Hz, at 3 250 Hz; 4x-oversampled soft
 * clip x4 / x16 / x64; four-pole cabinet 5 kHz, at 3 6.5 kHz; the level offset
 * and the velocity law then apply after it) */
void la_set_gm_hybrid(const uint8_t *timbres, const uint8_t *on, const int16_t *level_att);
/* The same with 256 records: 128..255 serve parts on bank 127 (the GS
 * MT-32-compatible map; a record that is off plays the SC-55's sampled
 * voice). Without them a bank-127 part plays the MT-32 factory timbre of
 * its program at a median level. */
void la_set_gm_hybrid_n(const uint8_t *timbres, const uint8_t *on, const int16_t *level_att, int records);
/* GM/GS undefined drum kits: 0 (default) = silent as on the SC-55, 1 = Standard. */
void la_set_gm_kit_fallback(int standard);
/* Runtime GM CPU budget (cycles/sample for active voices; 0 = unlimited).
 * Defaults to LA_GM_CPU_BUDGET (16000 for dual-core); firmware lowers this
 * when running on a single core so voice stealing prevents audio underruns. */
void     la_set_gm_cpu_budget(uint32_t cycles);
uint32_t la_get_gm_cpu_budget(void);
/* Runtime GM active partial ceiling (0 = full LA_GM_PARTIAL_CAP; nonzero clamped
 * to [16, LA_GM_PARTIAL_CAP]). Used by the firmware's ring-fill adaptive guard to
 * prevent audio underruns under sustained >100% bursts; reset to 0 on la_init(). */
void     la_set_gm_partial_limit(uint32_t limit);
uint32_t la_get_gm_partial_limit(void);
/* Proactively fast-ramp-abort the single highest-steal-score active GM voice when
 * non-aborting active partials exceed the current GM partial limit. Returns 1 if a
 * voice was aborted, 0 otherwise. */
int      la_gm_trim_voice(void);
/* GM hybrid voices: a note-off earlier than this many ms after the note-on is held until then */
void la_set_gm_min_gate(uint32_t ms);
/* Debug (GM): hear only these parts (bit n = part n; 0 = all), dry; every part still plays,
 * so polyphony, the CPU budget and shedding decide as in the full mix */
void la_set_dbg_solo(uint16_t parts);
/* GM hybrid voices: the measured velocity floor on (default) or off (for measuring it) */
void la_set_gm_vel_floor(int on);
/* GM hybrid voices: scale every record's attack (Q8; 0 = the fitted table) - for measuring */
void la_set_gm_attack_scale(uint32_t q8);

/* ---- MT-32 memory image. SysEx (M3) writes these; the engine reads them. ----
 * Layouts follow the published memory map:
 *   patch temp   : 9 parts x 16 bytes (8 patch bytes, output level, panpot, 6 spare)
 *   rhythm setup : 64 keys x 4 bytes (timbre, level, pan, reverb)
 *   timbre temp  : 8 parts x 256 bytes (246 used)
 *   patch memory : 128 x 8 bytes
 *   timbre memory: 64 x 256 bytes
 *   system       : 23 bytes
 */
#define LA_PATCH_TEMP_STRIDE 16
#define LA_SYSTEM_SIZE       23
enum {
    LA_SYS_MASTER_TUNE = 0, LA_SYS_REVERB_MODE = 1, LA_SYS_REVERB_TIME = 2, LA_SYS_REVERB_LEVEL = 3,
    LA_SYS_RESERVE = 4, LA_SYS_CHANNEL = 13, LA_SYS_MASTER_VOLUME = 22
};
enum {
    LA_PATCH_TIMBRE_GROUP = 0, LA_PATCH_TIMBRE_NUM = 1, LA_PATCH_KEY_SHIFT = 2, LA_PATCH_FINE_TUNE = 3,
    LA_PATCH_BENDER_RANGE = 4, LA_PATCH_ASSIGN_MODE = 5, LA_PATCH_REVERB = 6,
    LA_PATCH_OUTPUT_LEVEL = 8, LA_PATCH_PANPOT = 9
};

uint8_t *la_mem_patch_temp(void);
uint8_t *la_mem_rhythm_setup(void);
uint8_t *la_mem_timbre_temp(void);
uint8_t *la_mem_patch_memory(void);
uint8_t *la_mem_timbre_memory(void);
uint8_t *la_mem_system(void);

/* Call after writing the system area or a part's patch temp so derived state
 * (channel map, reserve, master volume) is refreshed. */
void la_system_changed(void);

/* Program change semantics: copy patch memory[n] into the part's patch temp
 * and resolve its timbre into timbre temp. Exposed for tests and SysEx. */
void la_part_program(uint8_t part, uint8_t program);

/* All-parameters reset (SysEx 7F 00 00 or power-on state): memory image back
 * to defaults, all voices silenced. The PCM bank pointer is kept. */
void la_reset_all(void);

/* LCD contents from MT-32 (20 chars) or SC-55/GS (up to 32 chars) SysEx, NUL-terminated. */
const char *la_display_text(void);

/* Host tracing of SysEx handling (see mt32_sysex.h for event kinds). */
#include "mt32_sysex.h"
void la_set_trace(la_trace_cb cb, void *ctx);

/* Introspection for tests and UI. */
uint32_t la_active_partials(void);
/* partials playing a coded wave (each holds a reader, ADR-0007) */
uint32_t la_qx_readers(void);
/* GM: partials shed and notes stolen so far (the CPU budget, polyphony) */
void la_gm_budget_stats(uint32_t *shed, uint32_t *stolen);
uint32_t la_active_voices(void);
uint32_t la_part_partials(uint8_t part);     /* partials allocated to a part */
/* Per-part logarithmically scaled activity meter (0..255, instant attack / smooth decay). */
void     la_part_levels(uint8_t out[LA_PARTS]);

#endif
