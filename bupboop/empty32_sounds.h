/* Plays recorded sounds next to the synth. TEST ONLY. Included by empty32_glue.c.
 *
 * Sound bank (command 7, then the bytes on the data port):
 *   1 byte   number of sounds (1-255)
 *   9 bytes each: offset (3, from the bank's start), samples (3), rate in Hz (2), low byte first; level (1, 128 = full)
 *   the sounds: QOAX streams of 2, 3 or mixed bits (tools/qoax; a .qx file without its 24-byte header), decoded by
 *   the engine's la_qoax.c. 8 bytes must follow the last one. */
#include "la_qoax.h"
#define BANK_MAX (512 * 1024)     /* (the planned chip: an STM32H743, 1 MB of RAM) */
#define VOICES   8
#define SAME_MAX 2              /* one sound at most this often at once */

typedef struct {
    la_qx_dec_t dec;
    int16_t  buf[LA_QX_RUN];                /* decoded, not played yet */
    uint32_t have, at, rate, frac, age;
    int      h[4], on, n, tail, vol;
} voice_t;

static uint8_t  bank[BANK_MAX];
static uint32_t bank_len;
static voice_t  voice[VOICES];
static uint32_t voice_age;

static void sounds_stop(void) { memset(voice, 0, sizeof voice); }

static int sound_on(int n)
{
    int c = 0;
    for (int v = 0; v < VOICES; v++) c += voice[v].on && voice[v].n == n;
    return c;
}

static void sound_stop(int n)
{
    for (int v = 0; v < VOICES; v++) if (voice[v].n == n) voice[v].on = 0;
}

/* The chip picks the voice: a free one, else the oldest; the sound's own oldest when it plays SAME_MAX times already */
static void sound_play(int n)
{
    int same = sound_on(n) >= SAME_MAX, best = -1;
    for (int v = 0; v < VOICES; v++) {
        if (!same && !voice[v].on) { best = v; break; }
        if (same && !(voice[v].on && voice[v].n == n)) continue;
        if (best < 0 || (int32_t)(voice[v].age - voice[best].age) < 0) best = v;
    }
    voice_t *o = &voice[best];
    uint32_t e = 1 + (uint32_t)n * 9;
    o->on = 0;
    if (!bank_len || n >= bank[0] || e + 9 > bank_len) return;
    const uint8_t *d = bank + e;
    uint32_t pos = d[0] | d[1] << 8 | d[2] << 16, left = d[3] | d[4] << 8 | d[5] << 16, rate = d[6] | d[7] << 8;
    if (pos >= bank_len || !rate || rate > LA_SAMPLE_RATE) return;
    if (!left) return;
    memset(o, 0, sizeof *o);
    la_qx_init(&o->dec.s, bank + pos, left, left);
    o->rate = rate;
    o->vol = d[8];
    o->on = 1;
    o->n = n;
    o->age = ++voice_age;
}

static void voice_next(voice_t *o)
{
    memmove(o->h, o->h + 1, 3 * sizeof o->h[0]);
    if (o->at == o->have) {
        o->at = 0;
        o->have = o->dec.s.i < o->dec.s.n ? la_qx_run(&o->dec, o->buf, LA_QX_RUN) : 0;
        if (!o->have) {                                     /* the last samples run out of the filter */
            o->h[3] = 0;
            if (++o->tail > 3) o->on = 0;
            return;
        }
    }
    o->h[3] = o->buf[o->at++] * 2;                          /* the decoder gives half scale */
}

/* All voices, one sample at 32 kHz */
static int sounds_mix(void)
{
    int m = 0;
    for (int v = 0; v < VOICES; v++) {
        voice_t *o = &voice[v];
        if (!o->on) continue;
        o->frac += o->rate;
        if (o->frac >= LA_SAMPLE_RATE) { o->frac -= LA_SAMPLE_RATE; voice_next(o); }
        /* 4-point curve between h[1] and h[2] */
        int t = (int)((uint64_t)o->frac * 4096 / LA_SAMPLE_RATE), p = o->h[0], q = o->h[1], r = o->h[2], u = o->h[3];
        int64_t c1 = r - p, c2 = 2 * p - 5 * q + 4 * r - u, c3 = u - p + 3 * (q - r);
        m += (q + (int)((((((c3 * t >> 12) + c2) * t >> 12) + c1) * t) >> 13)) * o->vol >> 7;
    }
    return m;
}
