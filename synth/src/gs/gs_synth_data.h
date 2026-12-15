/* Synthesized GS variation timbres (bank > 0, e.g. Rain, Wind, Stream, Jetplane).
 * Pure const .rodata (0 B SRAM), searched before falling back to sampled SC-55 voices. */
#ifndef GS_SYNTH_DATA_H
#define GS_SYNTH_DATA_H
#include <stdint.h>

typedef struct {
    uint8_t bank;
    uint8_t prog;
    uint8_t flags;
    uint8_t layer_bank;   /* 0xFF = no SC-55 sample layer */
    uint8_t layer_prog;   /* SC-55 program (0..127) to layer */
    uint8_t layer_pmask;  /* bitmask of SC-55 partials to play (e.g. 1 = partial 0 only) */
    uint8_t layer_level;  /* 0..127 layer level (quadratic gain law) */
    uint8_t vowel;        /* 0 = default la_gm_vowel[prog], >0 = explicit formant bank */
    int32_t att;
    uint8_t timbre[246];
} gs_hyb_entry_t;

extern const gs_hyb_entry_t gs_hyb_entries[];
extern const uint32_t       gs_hyb_entry_count;

#endif
