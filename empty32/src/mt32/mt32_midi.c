#include "mt32_midi.h"

void la_midi_parser_init(la_midi_parser_t *p)
{
    p->len = 0;
    p->need = 0;
    p->running = 0;
    p->in_sysex = 0;
    p->sx_len = 0;
}

void la_midi_parser_feed(la_midi_parser_t *p, uint8_t b, la_midi_cb cb, void *ctx)
{
    if (b >= 0xF8u) {                          /* real-time: deliver, no state change */
        cb(&b, 1, ctx);
        return;
    }

    if (b & 0x80u) {                           /* status byte */
        if (p->in_sysex) {
            p->in_sysex = 0;
            if (b == 0xF7u) {
                if (p->sx_len < LA_SYSEX_MAX) p->sx[p->sx_len++] = 0xF7u;
                cb(p->sx, p->sx_len, ctx);
                return;
            }
            /* Any other status aborts the SysEx; fall through and parse it. */
        }
        if (b == 0xF0u) {
            p->in_sysex = 1;
            p->sx_len = 1;
            p->sx[0] = 0xF0u;
            p->len = 0;
            return;
        }
        if (b == 0xF7u) return;                /* stray end-of-exclusive */

        p->msg[0] = b;
        p->len    = 1;
        p->need   = la_midi_data_len(b);
        if (b >= 0xF0u) {
            p->running = 0;                    /* system common cancels running status */
            if (p->need == 0) { cb(p->msg, 1, ctx); p->len = 0; }
        } else {
            p->running = b;
        }
        return;
    }

    /* data byte */
    if (p->in_sysex) {
        if (p->sx_len < LA_SYSEX_MAX) p->sx[p->sx_len++] = b;
        return;
    }
    if (p->len == 0) {
        if (!p->running) return;               /* orphan data byte */
        p->msg[0] = p->running;
        p->len    = 1;
        p->need   = la_midi_data_len(p->running);
    }
    p->msg[p->len++] = b;
    if (p->len == (uint8_t)(p->need + 1)) {
        cb(p->msg, p->len, ctx);
        p->len = 0;
    }
}
