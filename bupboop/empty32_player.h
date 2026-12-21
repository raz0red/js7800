/* Plays a standard MIDI file held in the sound chip's own memory. TEST ONLY.
 * Included by empty32_glue.c. Formats 0 and 1. A CC 111 marks the loop point;
 * without one the song loops to its start. */
#define SONG_MAX   (128 * 1024)
#define TRACKS_MAX 32

typedef struct { uint32_t pos, end, due; uint8_t run, done; } track_t;
typedef struct {
    track_t  tr[TRACKS_MAX];
    uint32_t tick;
    uint32_t tempo;         /* microseconds a beat */
    uint64_t acc;           /* microseconds x division not yet played */
} song_pos_t;

static uint8_t    song[SONG_MAX];
static uint32_t   song_len;
static song_pos_t sp, sp_loop;
static uint32_t   n_tracks, division;
static int        playing, paused, looping, has_loop, settle, player_vol = 127;

/* the player's MIDI goes to the synth as the game's does: queued, at MIDI cable speed (3.125 bytes a ms), as a
 * sequencer drives a sound module. (Handed over all at once, a dense passage stalled the synth's voice allocation.) */
static void player_out(const uint8_t *m, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) { if (fifo_head - fifo_tail < FIFO_SIZE) fifo[fifo_head++ & (FIFO_SIZE - 1)] = m[i]; else dropped++; }
}

static uint32_t be(uint32_t p, int n) { uint32_t v = 0; while (n--) v = v << 8 | song[p++]; return v; }

static uint32_t vlq(track_t *t)
{
    uint32_t v = 0;
    for (int i = 0; i < 4 && t->pos < t->end; i++) {
        uint8_t b = song[t->pos++];
        v = v << 7 | (b & 127);
        if (!(b & 128)) break;
    }
    return v;
}

static void all_off(void)
{
    fifo_tail = fifo_head;                                  /* (what was queued for the synth: dropped) */
    for (int c = 0; c < 16; c++) {
        uint8_t m[3] = { (uint8_t)(0xB0 | c), 120, 0 };     /* all sound off */
        la_midi_event(m, 3);
    }
}

static int player_start(int loop)
{
    static const uint8_t gm_on[] = { 0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7 };
    all_off();
    playing = paused = has_loop = 0;
    if (song_len < 22 || memcmp(song, "MThd", 4)) return 0;
    division = be(12, 2);
    if (!division || division & 0x8000) return 0;
    memset(&sp, 0, sizeof sp);
    sp.tempo = 500000;
    n_tracks = 0;
    uint32_t p = 14;
    while (p <= song_len - 8 && n_tracks < TRACKS_MAX) {
        uint32_t len = be(p + 4, 4);
        if (len > song_len - p - 8) len = song_len - p - 8;
        if (!memcmp(song + p, "MTrk", 4)) {
            track_t *t = &sp.tr[n_tracks++];
            t->pos = p + 8;
            t->end = p + 8 + len;
            t->due = vlq(t);
        }
        p += 8 + len;
    }
    if (!n_tracks) return 0;
    player_out(gm_on, sizeof gm_on);
    settle = 80;                                            /* ms */
    looping = loop;
    playing = 1;
    return 1;
}

/* One event of a track; returns 1 at a loop mark */
static int track_event(track_t *t)
{
    int mark = 0;
    if (t->pos >= t->end) { t->done = 1; return 0; }
    uint8_t s = song[t->pos];
    if (s & 0x80) t->pos++; else s = t->run;
    if (s == 0xFF) {
        uint8_t type = t->pos < t->end ? song[t->pos++] : 0x2F;
        uint32_t len = vlq(t);
        if (len > t->end - t->pos) len = t->end - t->pos;
        if (type == 0x51 && len == 3 && be(t->pos, 3)) sp.tempo = be(t->pos, 3);
        t->pos += len;
        if (type == 0x2F) { t->done = 1; return 0; }
    } else if (s == 0xF0 || s == 0xF7) {
        uint32_t len = vlq(t);
        if (len > t->end - t->pos) len = t->end - t->pos;
        if (s == 0xF0) { static const uint8_t f0 = 0xF0; player_out(&f0, 1); }
        player_out(song + t->pos, len);
        t->pos += len;
    } else if (s >= 0x80 && s < 0xF0) {
        uint32_t n = (s & 0xE0) == 0xC0 ? 1 : 2;
        if (t->end - t->pos < n) { t->done = 1; return 0; }
        uint8_t m[3] = { s, song[t->pos] & 127, n == 2 ? song[t->pos + 1] & 127 : 0 };
        t->run = s;
        t->pos += n;
        if ((s & 0xF0) == 0xB0 && m[1] == 111) mark = 1;
        else player_out(m, n + 1);
    } else {                                                /* damaged file */
        t->done = 1;
        return 0;
    }
    t->due += vlq(t);
    if (t->pos >= t->end) t->done = 1;
    return mark;
}

/* Called for each 1 ms block */
static void player_ms(void)
{
    if (!playing || paused) return;
    if (settle) { settle--; return; }
    sp.acc += (uint64_t)1000 * division;
    for (;;) {
        int alive = 0, mark = 0;
        for (uint32_t i = 0; i < n_tracks; i++) {
            track_t *t = &sp.tr[i];
            while (!t->done && t->due <= sp.tick) mark |= track_event(t);
            alive |= !t->done;
        }
        if (mark) { sp_loop = sp; has_loop = 1; }
        if (!alive) {
            if (!looping) playing = 0;
            else if (has_loop) {
                uint64_t acc = sp.acc;
                all_off();
                sp = sp_loop;
                sp.acc = acc;
            } else player_start(1);
            return;
        }
        if (sp.acc < sp.tempo) return;
        sp.acc -= sp.tempo;
        sp.tick++;
    }
}
