#include <string.h>
#include "la_qoax.h"
#include "la_fixed.h"
#include "la_config.h"
#include "la_tables.h"

static const int16_t qx_sf[16] = { 1, 7, 21, 45, 84, 138, 211, 304, 421, 562, 731, 928, 1157, 1419, 1715, 2048 };
/* dequantisation steps x 4 (QOA's 4-bit table and our 2- and 3-bit ones) */
static const int8_t qx_dq2[4]  = { 4, -4, 13, -13 };
static const int8_t qx_dq3[8]  = { 3, -3, 10, -10, 18, -18, 28, -28 };
static const int8_t qx_dq4[16] = { 2, -2, 6, -6, 10, -10, 14, -14, 19, -19, 25, -25, 32, -32, 40, -40 };

static uint32_t rd_bits(la_qx_state_t *s, uint32_t nb)        /* nb <= 16; may read 2 bytes past the field */
{
    const uint8_t *c = s->code + (s->bit >> 3);
    uint32_t v = ((uint32_t)c[0] << 16) | ((uint32_t)c[1] << 8) | c[2];
    v = (v >> (24u - (s->bit & 7u) - nb)) & ((1u << nb) - 1u);
    s->bit += nb;
    return v;
}

static int32_t rd_signed(la_qx_state_t *s, uint32_t nb)
{
    uint32_t v = rd_bits(s, nb);
    return (v & (1u << (nb - 1))) ? (int32_t)v - (int32_t)(1u << nb) : (int32_t)v;
}

static inline int32_t clamp16(int32_t v) { return la_sat16(v); }

void la_qx_init(la_qx_state_t *s, const uint8_t *code, uint32_t n, uint32_t ls)
{
    memset(s, 0, sizeof *s);
    s->code = code;
    s->n = n;
    s->ls = ls < n ? ls : n;
    s->att_start = (uint16_t)rd_bits(s, 16);
    s->att_len   = (uint16_t)rd_bits(s, 16);
    s->base      = (uint8_t)rd_bits(s, 2);
    s->inject    = (uint8_t)rd_bits(s, 1);
    if (s->inject) for (int k = 0; k < 4; k++) s->iw[k] = rd_signed(s, 16);
    s->w[2] = -(1 << 13);                                        /* QOA's start weights */
    s->w[3] = 1 << 14;
}

static void slice_start(la_qx_state_t *s)
{
    uint32_t b0 = s->i - s->i % LA_QX_BLOCK, b1 = b0 + LA_QX_BLOCK < s->n ? b0 + LA_QX_BLOCK : s->n;
    int att = s->use3 || (s->i >= s->att_start && s->i < (uint32_t)s->att_start + s->att_len);
    uint32_t nb = att ? 3u : s->base, sl = nb == 2 ? 30u : nb == 3 ? 20u : 15u;
    const int8_t *dq = nb == 2 ? qx_dq2 : nb == 3 ? qx_dq3 : qx_dq4;
    if (s->inject && s->i == s->att_start) memcpy(s->w, s->iw, sizeof s->w);
    int32_t sf = qx_sf[rd_bits(s, 4)];
    const uint32_t g = s->g + 2u;                               /* (dividing by 4 << g) */
    for (uint32_t k = 0; k < (1u << nb); k++) {                 /* round half away from zero, never 0 */
        int32_t a = sf * dq[k], m = (int32_t)(((uint32_t)(a < 0 ? -a : a) + (1u << (g - 1u))) >> g);
        s->dq[k] = (int16_t)(m ? (a < 0 ? -m : m) : (a < 0 ? -1 : 1));
    }
    s->nb = (uint8_t)nb;
    s->sl_left = (uint8_t)(s->i + sl < b1 ? sl : b1 - s->i);
}

uint32_t la_qx_run(la_qx_dec_t *d, int16_t *out, uint32_t max)
{
    la_qx_state_t *s = &d->s;
    if (!s->sl_left) {                                          /* (slices end at the block's end) */
        if (s->i % LA_QX_BLOCK == 0) {
            s->P = 0;
            if (rd_bits(s, 1)) {
                s->P = (uint16_t)rd_bits(s, 10);
                for (int k = 0; k < 3; k++) s->tq[k] = (int8_t)rd_signed(s, 6);
            }
            s->use3 = (uint8_t)rd_bits(s, 1);
            s->g    = (uint8_t)rd_bits(s, 3);
        }
        slice_start(s);
    }
    uint32_t n = s->sl_left < max ? s->sl_left : max;
    /* two passes, so each fits the registers: the residuals (through a bit window: bb's low `have`
     * bits are next), then the prediction */
    {
        const uint8_t *c = s->code + (s->bit >> 3);
        const uint32_t nb = s->nb, mask = (1u << nb) - 1u;
        uint32_t bb = *c++, have = 8u - (s->bit & 7u);
        const int16_t *dq = s->dq;
        for (uint32_t j = 0; j < n; j++) {
            if (have < nb) { bb = (bb << 8) | *c++; have += 8u; }
            have -= nb;
            out[j] = dq[(bb >> have) & mask];
        }
        s->bit += n * nb;
    }
    int16_t *yr = d->y;
    const uint32_t M = LA_QX_RING - 1u, P = s->P, ls = s->ls;
    const int32_t t0 = s->tq[0], t1 = s->tq[1], t2 = s->tq[2];
    int32_t h0 = s->h[0], h1 = s->h[1], h2 = s->h[2], h3 = s->h[3];
    int32_t w0 = s->w[0], w1 = s->w[1], w2 = s->w[2], w3 = s->w[3];
    uint32_t i = s->i;
    /* the pitch taps are on from P + 1 samples past the stream's start and, in the loop, past its
     * start (they never reach before it): runs with them constantly on or off */
#define QX_SAMPLE(TAPS) do {                                                                            \
        int32_t r = *out, lt = 0;                                                                       \
        if (TAPS) lt = (t0 * yr[(i - P + 1u) & M] + t1 * yr[(i - P) & M] + t2 * yr[(i - P - 1u) & M]) >> 5; \
        /* (32 bits: the fitted bank's largest sum is 2^28; codec_poc's self-check guards it) */      \
        int32_t y = clamp16(((h0 * w0 + h1 * w1 + h2 * w2 + h3 * w3) >> 13) + lt + r);                  \
        yr[i & M] = (int16_t)y;                                                                         \
        *out++ = (int16_t)y;                                                                            \
        int32_t u = (TAPS) ? clamp16(y - lt) : y, dr = r >> 4;  /* LMS update on the pitch residue */ \
        w0 += h0 < 0 ? -dr : dr; w1 += h1 < 0 ? -dr : dr; w2 += h2 < 0 ? -dr : dr; w3 += h3 < 0 ? -dr : dr; \
        h0 = h1; h1 = h2; h2 = h3; h3 = u;                                                              \
        i++;                                                                                            \
    } while (0)
    /* (four at a time with the history's names rotated: HA the oldest, then the newest) */
#define QX_ROT(TAPS, HA, HB, HC, HD) do {                                                               \
        int32_t r = *out, lt = 0;                                                                       \
        if (TAPS) lt = (t0 * yr[(i - P + 1u) & M] + t1 * yr[(i - P) & M] + t2 * yr[(i - P - 1u) & M]) >> 5; \
        int32_t y = clamp16(((HA * w0 + HB * w1 + HC * w2 + HD * w3) >> 13) + lt + r);                  \
        yr[i & M] = (int16_t)y;                                                                         \
        *out++ = (int16_t)y;                                                                            \
        int32_t dr = r >> 4;                                                                            \
        w0 += HA < 0 ? -dr : dr; w1 += HB < 0 ? -dr : dr; w2 += HC < 0 ? -dr : dr; w3 += HD < 0 ? -dr : dr; \
        HA = (TAPS) ? clamp16(y - lt) : y;                                                              \
        i++;                                                                                            \
    } while (0)
#define QX_FOUR(TAPS) do {                                                                              \
        QX_ROT(TAPS, h0, h1, h2, h3); QX_ROT(TAPS, h1, h2, h3, h0);                                     \
        QX_ROT(TAPS, h2, h3, h0, h1); QX_ROT(TAPS, h3, h0, h1, h2);                                     \
    } while (0)
    for (uint32_t left = n; left; ) {
        uint32_t e = left, on = (i >= ls ? ls : 0u) + P + 1u;
        int taps = P && i >= on;
        if (P && !taps && on - i < e) e = on - i;
        if (P && i < ls && ls - i < e) e = ls - i;
        left -= e;
        if (taps) { for (; e >= 4; e -= 4) QX_FOUR(1); while (e--) QX_SAMPLE(1); }
        else      { for (; e >= 4; e -= 4) QX_FOUR(0); while (e--) QX_SAMPLE(0); }
    }
#undef QX_SAMPLE
#undef QX_ROT
#undef QX_FOUR
    s->h[0] = h0; s->h[1] = h1; s->h[2] = h2; s->h[3] = h3;
    s->w[0] = w0; s->w[1] = w1; s->w[2] = w2; s->w[3] = w3;
    s->sl_left = (uint8_t)(s->sl_left - n);
    s->i = i;
    return n;
}

int32_t la_qx_decode(la_qx_dec_t *d)
{
    int16_t y;
    la_qx_run(d, &y, 1);
    return y;
}

void la_qx_snapshot(la_qx_state_t *snap, la_qx_dec_t *scratch, const uint8_t *code, uint32_t n, uint32_t ls)
{
    la_qx_init(&scratch->s, code, n, ls);
    while (scratch->s.i < scratch->s.ls) (void)la_qx_decode(scratch);
    *snap = scratch->s;
}

/* m = round(32767 + 2048 log2(|y| / 16383.5)), as tools/codec_poc.py la32_encode, through
 * la_log2_q30's steps (inlined here: once a sample read). With a = 2^n (1 + x), la_log2_q30(a << 15)
 * is (n - 15) 2^24 + f(x); (32767 - 2048 log2 16383.5 + 0.5) in Q24 is 68712600926
 * = 2048 * 33551074 + 1374, and floor((2048 v + 1374) / 2^24) = floor(v / 2^13), so
 * m = 2048 n + floor((f + 33551074) / 2^13). */
uint16_t la_qx_word(int32_t y)
{
    if (!y) return 0;
    uint32_t a = (uint32_t)(y < 0 ? -y : y);
    int32_t  n = 31 - (int32_t)__builtin_clz(a);
    uint32_t v = a << (31 - n);
    uint32_t idx = (v >> 23) & 0xFFu, frac = (v >> 15) & 0xFFu;
    int32_t  f0 = la_log2_frac_q24[idx], f1 = la_log2_frac_q24[idx + 1];
    int32_t  m = (n << 11) + ((f0 + (((f1 - f0) * (int32_t)frac) >> 8) + 33551074) >> 13);
    if (m > 32767) m = 32767;
    return (uint16_t)(m | (y < 0 ? 0x8000u : 0u));
}

/* ---- loop cache: a looped wave's loop as words, filled by whichever voice decodes it, then read
 * by every voice in that loop (no decoding: the loop replays the same samples every pass) ---- */

typedef struct {
    const la_qx_state_t *key;            /* the wave's loop start state (NULL: free) */
    uint32_t len, fill, used;            /* loop length; words written from its start; last use */
    uint16_t refs;                       /* readers reading it */
    uint16_t w[LA_QX_LC_LEN];
} lc_slot_t;

#if LA_QX_PLAYBACK
static lc_slot_t  g_lc[LA_QX_LC_SLOTS];
static uint32_t   g_lc_clock;
static la_qx_rd_t g_rd[LA_QX_READERS];
static uint8_t    g_rd_used[LA_QX_READERS];

la_qx_rd_t *la_qx_rd_alloc(void)
{
    for (uint32_t k = 0; k < LA_QX_READERS; k++)
        if (!g_rd_used[k]) { g_rd_used[k] = 1; return &g_rd[k]; }
    return NULL;
}

void la_qx_rd_free(la_qx_rd_t *r)
{
    if (!r) return;
    if (r->slot >= 0) g_lc[r->slot].refs--;
    r->slot = -1;
    r->lc_readonly = 0;
    r->lw = NULL;
    g_rd_used[r - g_rd] = 0;
}

void la_qx_reset(void)
{
    memset(g_rd_used, 0, sizeof g_rd_used);
    for (uint32_t k = 0; k < LA_QX_LC_SLOTS; k++) { g_lc[k].key = NULL; g_lc[k].refs = 0; }
}

uint32_t la_qx_readers_used(void)
{
    uint32_t n = 0;
    for (uint32_t k = 0; k < LA_QX_READERS; k++) n += g_rd_used[k];
    return n;
}

static int lc_find(const la_qx_state_t *key)
{
    for (int k = 0; k < (int)LA_QX_LC_SLOTS; k++)
        if (g_lc[k].key == key) return k;
    return -1;
}

/* the slot filling for key: found, or a free / least recently used unread one taken */
static int lc_claim(const la_qx_state_t *key, uint32_t len)
{
    int k = lc_find(key);
    if (k >= 0 || len > LA_QX_LC_LEN) return k;
    for (int j = 0; j < (int)LA_QX_LC_SLOTS; j++)
        if (!g_lc[j].refs && (k < 0 || !g_lc[j].key || (g_lc[k].key && g_lc[j].used < g_lc[k].used))) k = j;
    if (k < 0) return -1;
    g_lc[k].key = key;
    g_lc[k].len = len;
    g_lc[k].fill = 0;
    return k;
}

/* buf holds samples i0.. of a loop that has no complete slot yet: its words from the fill point */
static void lc_fill(la_qx_rd_t *r, uint32_t i0)
{
    const la_qx_state_t *s = &r->d.s;
    int k = lc_claim(r->snap, s->n - s->ls);
    if (k < 0) return;
    lc_slot_t *c = &g_lc[k];
    c->used = ++g_lc_clock;
    for (uint32_t p = s->ls + c->fill; c->fill < c->len && p >= i0 && p < i0 + r->bn; p++)
        c->w[c->fill++] = r->buf[p - i0];
}

static int lc_attach_at(la_qx_rd_t *r, uint32_t cur)
{
    const la_qx_state_t *s = &r->d.s;
    int k = lc_find(r->snap);
    if (k < 0 || g_lc[k].fill < g_lc[k].len) return 0;
    g_lc[k].refs++;
    g_lc[k].used = ++g_lc_clock;
    r->slot = (int8_t)k;
    r->lj = (uint16_t)(cur - s->ls);
    r->llen = (uint16_t)g_lc[k].len;
    r->lw = g_lc[k].w;
    r->bk = r->bn = 0;
    return 1;
}

/* in the loop with its slot complete: read from there */
static int lc_attach(la_qx_rd_t *r)
{
    return lc_attach_at(r, r->d.s.i);
}

int la_qx_rd_needs_fill(const la_qx_rd_t *r, uint32_t block_adv)
{
    if (!r || r->slot >= 0 || !r->snap) return 0;
    const la_qx_state_t *s = &r->d.s;
    if (s->n - s->ls > LA_QX_LC_LEN) return 0;
    /* block_adv == 0 signals block 0 before pitch/inc is computed: pin to Core 0 so
     * fast-advancing or loop-crossing voices attach/fill g_lc[] safely without Core 1
     * decoding the whole block with lc_readonly=1. */
    if (block_adv == 0u) return 1;
    if (s->i < s->ls && block_adv < s->ls - s->i) return 0;
    return 1;
}
#else
la_qx_rd_t *la_qx_rd_alloc(void) { return NULL; }
void        la_qx_rd_free(la_qx_rd_t *r) { (void)r; }
void        la_qx_reset(void) {}
uint32_t    la_qx_readers_used(void) { return 0; }
static lc_slot_t g_lc[1];
static void lc_fill(la_qx_rd_t *r, uint32_t i0) { (void)r; (void)i0; }
static int  lc_attach_at(la_qx_rd_t *r, uint32_t cur) { (void)r; (void)cur; return 0; }
static int  lc_attach(la_qx_rd_t *r) { (void)r; return 0; }
int         la_qx_rd_needs_fill(const la_qx_rd_t *r, uint32_t block_adv) { (void)r; (void)block_adv; return 0; }
#endif

/* buf empty: the next run (the loop start state at the stream's end), or the loop cache */
static void refill(la_qx_rd_t *r)
{
    la_qx_state_t *s = &r->d.s;
    if (s->i >= s->n) {
        if (!r->snap) {                                          /* one-shot: hold the last linear sample */
            if (!r->done) r->last = (uint16_t)r->d.y[(s->n - 1u) & (LA_QX_RING - 1u)];
            r->done = 1;
            return;
        }
        *s = *r->snap;
    }
    if (r->snap && s->i >= s->ls) {
        if (!r->lc_readonly) { if (lc_attach(r)) return; }
        else r->lc_readonly = 2;                                 /* flag Core 0 to try attaching after wait() */
    }
    /* Keep decoded linear int16 samples directly (skips linear->log16->linear round-trip). */
    uint32_t i0 = s->i, n = la_qx_run(&r->d, (int16_t *)r->buf, LA_QX_RUN);
    r->bn = (uint8_t)n;
    r->bk = 0;
    if (!r->lc_readonly && r->snap && s->i > s->ls) lc_fill(r, i0);
}

static uint16_t rd_next(la_qx_rd_t *r)
{
    if (r->slot < 0 && r->bk == r->bn) refill(r);
    if (r->slot >= 0) {
        const lc_slot_t *c = &g_lc[r->slot];
        uint16_t v = c->w[r->lj];
        if (++r->lj == c->len) r->lj = 0;
        return v;
    }
    if (r->bk == r->bn) return r->last;                          /* (one-shot ended) */
    return r->buf[r->bk++];
}

/* passes over k samples without converting them (O(1) on loop cache, one-shot end, or loop snapshot) */
static void rd_skip(la_qx_rd_t *r, uint32_t k)
{
    if (!k) return;
    if (r->slot >= 0) {
        uint32_t len = g_lc[r->slot].len, j = r->lj + k;
        if (j >= len) j %= len;
        r->lj = (uint16_t)j;
        return;
    }
    uint32_t rem = (uint32_t)(r->bn - r->bk);
    if (k <= rem) {
        r->bk = (uint8_t)(r->bk + k);
        return;
    }
    k -= rem;
    r->bk = r->bn = 0;

    la_qx_state_t *s = &r->d.s;
    if (!r->snap) {
        if (r->done) return;
        if (k >= s->n - s->i) {
            s->i = s->n;
            r->done = 1;
            r->last = 0;
            return;
        }
    } else {
        uint32_t llen = s->n - s->ls;
        if (s->i < s->ls && k >= s->ls - s->i) {
            k -= (s->ls - s->i);
            *s = *r->snap;
        }
        if (s->i >= s->ls) {
            if (!r->lc_readonly && lc_attach(r)) {
                uint32_t len = g_lc[r->slot].len, j = r->lj + k;
                if (j >= len) j %= len;
                r->lj = (uint16_t)j;
                return;
            }
            if (k >= s->n - s->i) {
                k -= (s->n - s->i);
                if (k >= llen) k %= llen;
                *s = *r->snap;
                if (!r->lc_readonly && lc_attach(r)) {
                    uint32_t len = g_lc[r->slot].len, j = r->lj + k;
                    if (j >= len) j %= len;
                    r->lj = (uint16_t)j;
                    return;
                }
            }
        }
    }

    while (k) {
        if (r->slot >= 0) {
            uint32_t len = g_lc[r->slot].len, j = r->lj + k;
            if (j >= len) j %= len;
            r->lj = (uint16_t)j;
            return;
        }
        if (r->bk == r->bn) {
            refill(r);
            if (r->slot >= 0) continue;
            if (r->bk == r->bn) return;                          /* (one-shot ended) */
        }
        uint32_t t = (uint32_t)(r->bn - r->bk);
        if (t > k) t = k;
        r->bk = (uint8_t)(r->bk + t);
        k -= t;
    }
}

void la_qx_rd_jump_loop(la_qx_rd_t *r, const la_qx_state_t *snap)
{
#if LA_QX_PLAYBACK
    if (r->slot >= 0) g_lc[r->slot].refs--;
#endif
    r->d.s = *snap;
    r->snap = snap;
    r->bn = r->bk = r->done = 0;
    r->slot = -1;
    r->lw = NULL;
    r->last = 0;
#if LA_QX_PLAYBACK
    /* Pre-fill a cacheable loop in one pass on Core 0 so pitch-wrapped looped waves
     * (e.g. 2048x speed) attach to g_lc[] immediately instead of re-decoding the loop
     * on every sample of the block. */
    if (!r->lc_readonly && snap->n - snap->ls <= LA_QX_LC_LEN) {
        if (!lc_attach(r) && lc_claim(snap, snap->n - snap->ls) >= 0) {
            while (r->d.s.i < r->d.s.n && r->slot < 0) {
                refill(r);
                r->bk = r->bn;
            }
            if (r->slot < 0) {
                r->d.s = *snap;
                r->bn = r->bk = 0;
                (void)lc_attach(r);
            }
        }
    }
#endif
    r->win[1] = rd_next(r);
    r->win[0] = r->win[1];
    r->win[2] = rd_next(r);
    r->win[3] = rd_next(r);
}

void la_qx_rd_start(la_qx_rd_t *r, const uint8_t *code, uint32_t n, uint32_t ls, const la_qx_state_t *snap)
{
    la_qx_init(&r->d.s, code, n, ls);
    r->snap = ls < n ? snap : NULL;
    r->bn = r->bk = r->done = 0;
    r->slot = -1;
    r->lc_readonly = 0;
    r->lw = NULL;
    r->last = 0;
    r->win[1] = rd_next(r);
    r->win[0] = r->win[1];
    r->win[2] = rd_next(r);
    r->win[3] = rd_next(r);
}

void la_qx_rd_step_slow(la_qx_rd_t *r, uint32_t steps)
{
    if (steps > 4) { rd_skip(r, steps - 4); steps = 4; }        /* passed over: the window is the last 4 */
    while (steps--) {
        r->win[0] = r->win[1]; r->win[1] = r->win[2]; r->win[2] = r->win[3];
        r->win[3] = rd_next(r);
    }
}

void la_qx_rd_try_attach(la_qx_rd_t *r)
{
    if (!r || r->slot >= 0 || !r->snap) return;
    la_qx_state_t *s = &r->d.s;
    uint32_t rem = (uint32_t)(r->bn - r->bk);
    uint32_t cur = s->i - rem;
    if (cur >= s->n) {
        *s = *r->snap;
        r->bk = r->bn = 0;
        cur = s->i;
    }
    if (cur >= s->ls) lc_attach_at(r, cur);
}
