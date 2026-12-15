/* Engine-internal hooks shared between la_synth.c and the MT-32 interface
 * layer. Not part of the public API. */
#ifndef LA_INTERNAL_H
#define LA_INTERNAL_H

#include <stdint.h>
#include "mt32_sysex.h"

/* Reload a part's timbre temp from its patch temp (group/number). */
void la_part_refresh_timbre(uint8_t part);

/* Writable display buffer (MT32_DISPLAY_LEN chars, not NUL-terminated inside). */
char *la_internal_display(void);

/* GS: mark a part as a drum part. */
void la_internal_set_rhythm(uint8_t part, int on);

/* GS: one part parameter (SysEx 40 1x aa, part 0..15 as channels 1..16); addresses
 * from 0x80 are private (bulk dump fields): */
enum { LA_GS_PART_RXFLAGS = 0x80, LA_GS_PART_MODE = 0x81, LA_GS_PART_MOD_PITCH = 0x82, LA_GS_PART_SCALE = 0x90 };
void la_internal_gs_part(uint8_t part, uint8_t addr, uint8_t v);
/* GS reset / GM System On (notes cut, parts and drum setups to their defaults, NRPN received) */
void la_gs_reset(void);
/* GS drum setup (bulk dump 49): map 0/1, array (0 play note, 1 level, 2 group, 3 pan, 4 reverb,
 * 5 chorus, 6 receive flags), key, value */
void la_internal_gs_drum(uint8_t map, uint8_t array, uint8_t key, uint8_t v);

/* GS: master volume 0..127 (square law) and effect parameters 40 01 30..3F. */
void la_internal_gm_master(uint8_t v);
void la_internal_gs_fx(uint8_t addr, uint8_t value);

/* Emit a trace event to the host, if a callback is installed. */
void la_internal_trace(uint8_t kind, uint32_t addr, uint32_t len);

#endif
