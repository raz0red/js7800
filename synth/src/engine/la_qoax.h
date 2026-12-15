/* Coded sample playback (ADR-0007): QOA slice coding with pitch prediction,
 * the fitted bank's codec. Decoded while a voice plays, one sample at a time.
 *
 * Stream (per wave, MSB-first bits, byte-aligned start):
 *   header  att_start 16, att_len 16, base bits 2 (2..4), start weights 1
 *           [+ 4 x 16 signed: LMS weights loaded at the onset window's start]
 *   block   (every 480 samples) pitch 1 [+ lag 10, 3 x 6 signed taps],
 *           3-bit block 1, gain step 3
 *   slice   scale 4, then one residual code per sample (base bits; 3 bits in a
 *           3-bit block or the onset window). Slices: 30 / 20 / 15 samples for
 *           2 / 3 / 4 bits, cut at the block and stream end.
 * Loops: the encoder keeps pitch prediction inside the loop once past its start
 * (taps never read before it), so a loop replays from the decoder state saved
 * at the loop start without its history (la_qx_state_t, about 70 bytes).
 */
#ifndef LA_QOAX_H
#define LA_QOAX_H

#include <stdint.h>

#define LA_QX_BLOCK 480u
#define LA_QX_RING  1024u                /* pitch lags 16..1023, taps reach lag + 1 */

typedef struct {
    const uint8_t *code;
    uint32_t bit;                        /* next bit to read */
    uint32_t i, n, ls;                   /* next sample; stream length; loop start (n: none) */
    uint16_t att_start, att_len, P;
    uint8_t  base, inject, use3, g, sl_left, nb;
    int8_t   tq[3];
    int16_t  dq[16];                     /* the current slice's dequantisation */
    int32_t  h[4], w[4], iw[4];
} la_qx_state_t;

typedef struct {
    la_qx_state_t s;
    int16_t y[LA_QX_RING];               /* decoded history, for the pitch taps */
} la_qx_dec_t;

#define LA_QX_RUN 30u                    /* the longest slice */

/* a stream of n samples looping back to ls (ls = n: one-shot) */
void    la_qx_init(la_qx_state_t *s, const uint8_t *code, uint32_t n, uint32_t ls);
/* decodes up to max samples (at most to the slice's end; s.i must be < s.n) into out; returns
 * how many (half scale: 16383.5 = full) */
uint32_t la_qx_run(la_qx_dec_t *d, int16_t *out, uint32_t max);
/* the next decoded sample */
int32_t la_qx_decode(la_qx_dec_t *d);
/* the state at the loop start, for la_qx_rd_t (decodes the stream up to it) */
void    la_qx_snapshot(la_qx_state_t *snap, la_qx_dec_t *scratch, const uint8_t *code, uint32_t n, uint32_t ls);
/* decoded sample -> LA32 sample word (bit 15 sign, log magnitude; spec 2.8.2) */
uint16_t la_qx_word(int32_t y);

/* a voice's reader: words in play order (loops wrap, one-shots hold the last),
 * win[1] at the current sample, win[0] the one before, win[2..3] the next.
 * In a wave's loop it reads the loop cache once some voice has filled it there. */
typedef struct {
    la_qx_dec_t d;
    const la_qx_state_t *snap;           /* loop start state, NULL for a one-shot */
    uint16_t buf[LA_QX_RUN];             /* decoded words, not yet read */
    uint8_t  bn, bk, done;               /* buf's fill and read index; one-shot ended */
    int8_t   slot;                       /* loop cache slot read (-1: decoding) */
    uint8_t  lc_readonly;                /* 1 (worker core): never mutate shared loop cache g_lc[] */
    uint16_t lj, llen;                   /* ... the next loop position there; the loop's length */
    const uint16_t *lw;                  /* ... its words (NULL: decoding) */
    uint16_t win[4], last;
} la_qx_rd_t;

/* still decoding (not reading the loop cache, not held at a one-shot's end) */
static inline int la_qx_rd_decoding(const la_qx_rd_t *r) { return !r->lw && !r->done; }

void la_qx_rd_start(la_qx_rd_t *r, const uint8_t *code, uint32_t n, uint32_t ls, const la_qx_state_t *snap);
void la_qx_rd_jump_loop(la_qx_rd_t *r, const la_qx_state_t *snap);
void la_qx_rd_step_slow(la_qx_rd_t *r, uint32_t steps);
void la_qx_rd_try_attach(la_qx_rd_t *r);
int  la_qx_rd_needs_fill(const la_qx_rd_t *r, uint32_t block_adv);

/* moves the window on by steps samples */
static inline void la_qx_rd_step(la_qx_rd_t *r, uint32_t steps)
{
    if (r->lw) {                                                /* in the loop cache */
        if (steps > 4) {
            uint32_t j = r->lj + steps - 4u;
            if (j >= r->llen) j %= r->llen;
            r->lj = (uint16_t)j;
            steps = 4;
        }
        while (steps--) {
            r->win[0] = r->win[1]; r->win[1] = r->win[2]; r->win[2] = r->win[3];
            r->win[3] = r->lw[r->lj];
            if (++r->lj == r->llen) r->lj = 0;
        }
    } else if (steps <= (uint32_t)(r->bn - r->bk)) {            /* (the usual case: in the buffer) */
        if (steps > 4) { r->bk = (uint8_t)(r->bk + steps - 4u); steps = 4; }
        while (steps--) {
            r->win[0] = r->win[1]; r->win[1] = r->win[2]; r->win[2] = r->win[3];
            r->win[3] = r->buf[r->bk++];
        }
    } else
        la_qx_rd_step_slow(r, steps);
}

/* the shared readers (LA_QX_READERS; NULL when all are in use) and the loop cache */
la_qx_rd_t *la_qx_rd_alloc(void);
void        la_qx_rd_free(la_qx_rd_t *r);
void        la_qx_reset(void);
uint32_t    la_qx_readers_used(void);

#endif
