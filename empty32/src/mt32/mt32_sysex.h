/* MT-32 System Exclusive: DT1 writes into the memory image, RQ1 (ignored),
 * display text and the all-parameters reset. Interface facts come from the
 * published MIDI implementation; this file knows nothing about DSP.
 *
 * Addresses are three 7-bit bytes; the linear address is (a<<14)|(b<<7)|c,
 * which makes a 246-byte timbre at 08 xx 00 occupy a 256-byte linear slot
 * and lets a write run across byte boundaries naturally.
 */
#ifndef MT32_SYSEX_H
#define MT32_SYSEX_H

#include <stddef.h>
#include <stdint.h>

#define MT32_ID_ROLAND   0x41
#define MT32_ID_MODEL    0x16
#define SC55_ID_MODEL    0x45
#define MT32_CMD_RQ1     0x11
#define MT32_CMD_DT1     0x12

/* Linear base addresses of the memory regions. */
#define MT32_ADDR_PATCH_TEMP    0x00C000u   /* 03 00 00: 9 x 16 bytes */
#define MT32_ADDR_RHYTHM_SETUP  0x00C090u   /* 03 01 10: 64 x 4 bytes */
#define MT32_ADDR_TIMBRE_TEMP   0x010000u   /* 04 00 00: 8 x 256 bytes */
#define MT32_ADDR_PATCH_MEMORY  0x014000u   /* 05 00 00: 128 x 8 bytes */
#define MT32_ADDR_TIMBRE_MEMORY 0x020000u   /* 08 00 00: 64 x 256 bytes */
#define MT32_ADDR_SYSTEM        0x040000u   /* 10 00 00: 23 bytes */
#define MT32_ADDR_DISPLAY       0x080000u   /* 20 00 00: 20 chars */
#define MT32_ADDR_RESET         0x1FC000u   /* 7F 00 00 */

#define MT32_DISPLAY_LEN 20
#define SC55_DISPLAY_LEN 32
#define LA_DISPLAY_LEN   SC55_DISPLAY_LEN

enum {
    LA_TRACE_DT1 = 0,          /* addr, len: bytes written */
    LA_TRACE_BAD_CHECKSUM,
    LA_TRACE_UNKNOWN_ADDR,     /* addr: first byte outside any region */
    LA_TRACE_RQ1_IGNORED,
    LA_TRACE_RESET,
    LA_TRACE_DISPLAY,
    LA_TRACE_NOT_FOR_US        /* other manufacturer/model */
};

typedef struct {
    uint8_t  kind;
    uint32_t addr;             /* linear address */
    uint32_t len;
} la_trace_t;

typedef void (*la_trace_cb)(const la_trace_t *ev, void *ctx);

static inline uint32_t mt32_addr_linear(uint8_t a, uint8_t b, uint8_t c)
{
    return ((uint32_t)(a & 0x7F) << 14) | ((uint32_t)(b & 0x7F) << 7) | (c & 0x7F);
}

/* Returns the region name for a linear address, for host-side tracing. */
const char *mt32_region_name(uint32_t linear);

/* Handle one complete SysEx message (F0 ... F7). */
void mt32_sysex(const uint8_t *msg, size_t len);

#endif
