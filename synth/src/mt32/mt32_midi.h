/* Byte-stream MIDI parser: running status, real-time bytes anywhere, SysEx
 * reassembly. Produces complete messages via callback. No allocation.
 */
#ifndef MT32_MIDI_H
#define MT32_MIDI_H

#include <stddef.h>
#include <stdint.h>
#include "la_config.h"

typedef void (*la_midi_cb)(const uint8_t *msg, size_t len, void *ctx);

typedef struct {
    uint8_t  msg[3];
    uint8_t  len;
    uint8_t  need;             /* data bytes expected for msg[0] */
    uint8_t  running;          /* current running status, 0 if none */
    uint8_t  in_sysex;
    uint16_t sx_len;
    uint8_t  sx[LA_SYSEX_MAX];
} la_midi_parser_t;

void la_midi_parser_init(la_midi_parser_t *p);
void la_midi_parser_feed(la_midi_parser_t *p, uint8_t b, la_midi_cb cb, void *ctx);

/* Number of data bytes for a channel or system-common status byte. */
static inline uint8_t la_midi_data_len(uint8_t status)
{
    switch (status & 0xF0u) {
    case 0xC0: case 0xD0: return 1;
    case 0xF0:
        switch (status) {
        case 0xF1: case 0xF3: return 1;
        case 0xF2:            return 2;
        default:              return 0;
        }
    default: return 2;
    }
}

#endif
