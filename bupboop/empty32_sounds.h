/* Plays recorded sounds next to the synth. TEST ONLY. Included by empty32_glue.c.
 *
 * Sound bank (command 7, then the bytes on the data port):
 *   1 byte   number of sounds (1-255)
 *   9 bytes each: offset (3, from the bank's start), samples (3), rate in Hz (2), low byte first; start step (1)
 *   the sounds: IMA ADPCM, 4 bits a sample, low nibble first, each from predictor 0 */
#define BANK_MAX (256 * 1024)
#define VOICES   8
#define SAME_MAX 2              /* one sound at most this often at once */

typedef struct { uint32_t pos, left, rate, frac, age; int pred, step, last, nib, on, n; } voice_t;

static uint8_t  bank[BANK_MAX];
static uint32_t bank_len;
static voice_t  voice[VOICES];
static uint32_t voice_age;

static const int16_t ima_step[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
    1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
    7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767 };
static const int8_t ima_index[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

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
    if (left > (bank_len - pos) * 2) left = (bank_len - pos) * 2;
    memset(o, 0, sizeof *o);
    o->pos = pos; o->left = left; o->rate = rate; o->on = left > 0;
    o->step = d[8] > 88 ? 88 : d[8];
    o->n = n;
    o->age = ++voice_age;
}

static void voice_next(voice_t *o)
{
    o->last = o->pred;
    if (!o->left) { o->on = 0; return; }
    int c = o->nib ? bank[o->pos++] >> 4 : bank[o->pos] & 15, s = ima_step[o->step];
    o->nib ^= 1;
    o->left--;
    int d = s >> 3;
    if (c & 4) d += s;
    if (c & 2) d += s >> 1;
    if (c & 1) d += s >> 2;
    o->pred += c & 8 ? -d : d;
    if (o->pred > 32767) o->pred = 32767;
    if (o->pred < -32768) o->pred = -32768;
    o->step += ima_index[c & 7];
    if (o->step < 0) o->step = 0;
    if (o->step > 88) o->step = 88;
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
        m += o->last + (int)((int64_t)(o->pred - o->last) * o->frac / (int)LA_SAMPLE_RATE);
    }
    return m;
}
