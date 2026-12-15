/* Interface names from the MT-32 owner's manual: preset timbre names (the
 * ones the display shows), and the rhythm part key map. */
#ifndef MT32_NAMES_H
#define MT32_NAMES_H

#include <stdint.h>

/* 128 preset timbres: group A is 0..63, group B is 64..127. */
extern const char *const mt32_preset_names[128];

/* Rhythm key map: for MIDI keys 24..87, the rhythm timbre index (0..29) or
 * 0xFF for an unassigned key, plus the 30 rhythm timbre names. */
extern const uint8_t     mt32_rhythm_key_timbre[64];
extern const char *const mt32_rhythm_names[30];

/* The 128 PCM wave slot names. */
extern const char *const mt32_pcm_names[128];

#endif
