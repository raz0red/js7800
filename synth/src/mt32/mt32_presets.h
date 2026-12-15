/* Factory presets imported from the documented data (tools/import_factory.py, ADR-0004). */
#ifndef MT32_PRESETS_H
#define MT32_PRESETS_H

#include <stdint.h>

#ifndef LA_RHYTHM_KEYS
#define LA_RHYTHM_KEYS 85          /* MIDI keys 24..108 */
#endif

extern const uint8_t la_preset_timbres[128][246];
extern const uint8_t la_rhythm_timbres[30][246];
extern const uint8_t la_rhythm_setup_default[LA_RHYTHM_KEYS][4];
extern const uint8_t la_part_default_program[8];
extern const uint8_t la_part_default_pan[9];
extern const uint8_t la_part_default_reserve[9];
extern const uint16_t la_mt32_wave_pitch[128];   /* PCM wave pitch value at key 60, coarse C4 (spec 5) */

#endif
