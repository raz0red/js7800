/* PCM wave bank: the 128 (or 256 with the CM-32L bank) wave slots that the
 * timbre parameter "PCM wave number" indexes. Data lives in flash/XIP or a
 * host buffer; the engine only reads it.
 */
#ifndef LA_BANK_H
#define LA_BANK_H

#include <stdint.h>
#include "la_fixed.h"
#include "la_qoax.h"

enum {
    LA_CODEC_PCM16 = 0,      /* int16 samples (development) */
    LA_CODEC_LOG8  = 1,      /* 8-bit companded (M8) */
    LA_CODEC_ADPCM4 = 2,     /* YMZ 4-bit ADPCM via cleanym (M8) */
    LA_CODEC_LA32LOG = 3,    /* LA32 sample word: bit 15 sign, bits 0..14 log magnitude M (spec 2.8.2) */
    LA_CODEC_QOAX  = 4       /* QOA + pitch prediction (la_qoax.h); offset is a byte offset into code */
};

typedef struct {
    uint32_t offset;         /* first sample index into la_bank_t.pcm */
    uint32_t length;         /* samples */
    uint32_t loop_start;     /* samples from the wave start */
    uint32_t loop_len;       /* 0 = one-shot */
    la_log_t root_pitch;     /* octaves relative to A4 at which the wave plays at rate 1.0 */
    la_log_t gain;           /* octaves, applied after decode (<= 0 usually) */
    uint8_t  codec;
} la_wave_t;

typedef struct {
    uint32_t        n_waves;
    const la_wave_t *waves;
    const int16_t   *pcm;    /* PCM16 payload for now */
    const uint8_t   *code;   /* coded streams (LA_CODEC_QOAX) */
    const la_qx_state_t *qx_loop;   /* decoder state at loop start (direct-indexed, or via qx_loop_idx) */
    const uint16_t  *qx_loop_idx;   /* optional compact map: wave index -> qx_loop[] slot (0xFFFF = none) */
} la_bank_t;

static inline const la_qx_state_t *la_bank_qx_snap(const la_bank_t *b, const la_wave_t *w)
{
    if (!b || !b->qx_loop) return (const la_qx_state_t *)0;
    uint32_t i = (uint32_t)(w - b->waves);
    if (b->qx_loop_idx) {
        uint16_t k = b->qx_loop_idx[i];
        return k == 0xFFFFu ? (const la_qx_state_t *)0 : &b->qx_loop[k];
    }
    return &b->qx_loop[i];
}

#endif
