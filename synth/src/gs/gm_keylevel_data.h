/* GM hybrid level correction across the keyboard (tools/gm_keylevel.py) */
#ifndef GM_KEYLEVEL_DATA_H
#define GM_KEYLEVEL_DATA_H
#include <stdint.h>
#define GM_KEYLEVEL_POINTS 15          /* keys 24, 30 ... 108 */
/* rows: hybrid records (0..127 programs, 128..255 bank 127); attenuation, 16 units per octave */
extern const int8_t gm_keylevel[256][GM_KEYLEVEL_POINTS];
/* per hybrid record: the velocity reaching the SC-55's level floor (tools/gm_velfloor.py; 0 none) */
extern const uint8_t gm_velfloor[256];
/* per hybrid record: attack time scale on short notes (Q8, 0 = 1.0; tools/gm_shortnote.py) */
extern const uint16_t gm_attack_q8[256];
extern const uint8_t gm_lowcut_code[256];   /* gm_lowcut_data.c (tools/gm_lowcut.py) */
#endif
