/* Lock-free SPSC stereo output ring buffer & latency-mode controller (M8).
 *
 * Backing storage is fixed at LA_OUT_MAX_MS (64 ms = 2048 stereo frames = 8 KB).
 * Read/write cursors live in [0, 2 * CAP) on separate 32-byte cache lines so:
 *   - available frames = (wr >= rd) ? (wr - rd) : (2*CAP - rd + wr) in [0, CAP]
 *   - slot index       = (pos >= CAP) ? (pos - CAP) : pos
 *   - zero divisions/modulos, full CAP usable without a wasted sentinel slot
 *   - producer renders LA_BLOCK (32 frames) directly in-place with zero copy
 *     (CAP is a multiple of LA_BLOCK, so producer writes never wrap mid-block)
 *   - consumer reads arbitrary frame counts (e.g. 32, 64, 272 for JL_SRC, 512)
 *   - switching target latency mid-stream never clicks or drops samples:
 *     raising target renders ahead; lowering target pauses rendering until
 *     the consumer naturally drains to the new target.
 */
#include <string.h>
#include "la.h"

#define OUT_CAP  LA_OUT_CAP_FRAMES
#define OUT_WRAP (2u * OUT_CAP)

#ifdef __PI32V2__
static inline uint32_t out_load_acq(const volatile uint32_t *p)
{
    uint32_t v = *p;
    __asm__ volatile("csync" ::: "memory");
    return v;
}
static inline void out_store_rel(volatile uint32_t *p, uint32_t v)
{
    __asm__ volatile("csync" ::: "memory");
    *p = v;
    __asm__ volatile("csync" ::: "memory");
}
#else
static inline uint32_t out_load_acq(const volatile uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}
static inline void out_store_rel(volatile uint32_t *p, uint32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}
#endif

static struct {
    int16_t           buf[2u * OUT_CAP] __attribute__((aligned(32)));
    /* Producer-written cache line */
    volatile uint32_t wr __attribute__((aligned(32)));
    volatile uint32_t blocks_rendered;
    /* Consumer-written cache line */
    volatile uint32_t rd __attribute__((aligned(32)));
    volatile uint32_t min_fill_frames;
    volatile uint32_t underruns;
    /* Control cache line (written by UI/main, read by producer & UI) */
    volatile uint32_t target_frames __attribute__((aligned(32)));
    volatile uint32_t latency_mode;
} g_out;

static inline uint32_t ring_avail(uint32_t rd, uint32_t wr)
{
    return wr >= rd ? (wr - rd) : (OUT_WRAP - rd + wr);
}

static inline uint32_t ring_slot(uint32_t pos)
{
    return pos >= OUT_CAP ? (pos - OUT_CAP) : pos;
}

static inline uint32_t ring_advance(uint32_t pos, uint32_t n)
{
    pos += n;
    if (pos >= OUT_WRAP) pos -= OUT_WRAP;
    return pos;
}

static uint32_t target_frames_checked(void)
{
    uint32_t t = out_load_acq(&g_out.target_frames);
    if (!t) {
        t = LA_OUT_PLAYBACK_MS * LA_BLOCK;
        out_store_rel(&g_out.target_frames, t);
        out_store_rel(&g_out.latency_mode, LA_LATENCY_PLAYBACK);
    }
    return t;
}

void la_out_reset(void)
{
    uint32_t t = target_frames_checked();
    out_store_rel(&g_out.wr, 0u);
    out_store_rel(&g_out.rd, 0u);
    out_store_rel(&g_out.blocks_rendered, 0u);
    out_store_rel(&g_out.underruns, 0u);
    out_store_rel(&g_out.min_fill_frames, t);
}

void la_out_set_latency(uint8_t mode)
{
    uint8_t m = mode ? LA_LATENCY_PLAYBACK : LA_LATENCY_LOW;
    uint32_t ms = (m == LA_LATENCY_LOW) ? LA_OUT_LOW_MS : LA_OUT_PLAYBACK_MS;
    out_store_rel(&g_out.latency_mode, m);
    out_store_rel(&g_out.target_frames, ms * LA_BLOCK);
}

uint8_t la_out_get_latency(void)
{
    target_frames_checked();
    return (uint8_t)out_load_acq(&g_out.latency_mode);
}

void la_out_set_target_ms(uint32_t ms)
{
    if (ms < LA_OUT_MIN_MS) ms = LA_OUT_MIN_MS;
    if (ms > LA_OUT_MAX_MS) ms = LA_OUT_MAX_MS;
    out_store_rel(&g_out.latency_mode, ms <= LA_OUT_LOW_MS ? LA_LATENCY_LOW : LA_LATENCY_PLAYBACK);
    out_store_rel(&g_out.target_frames, ms * LA_BLOCK);
}

uint32_t la_out_get_target_ms(void)
{
    return target_frames_checked() >> LA_BLOCK_BITS;
}

int la_out_need_block(void)
{
    uint32_t target = target_frames_checked();
    uint32_t rd = out_load_acq(&g_out.rd);
    uint32_t wr = g_out.wr;
    uint32_t avail = ring_avail(rd, wr);
    return (avail < target) && ((OUT_CAP - avail) >= LA_BLOCK);
}

uint32_t la_out_pump(uint32_t max_blocks)
{
    uint32_t target = target_frames_checked();
    uint32_t done = 0u;
    uint32_t wr = g_out.wr;
    for (;;) {
        if (max_blocks && done >= max_blocks) break;
        uint32_t rd = out_load_acq(&g_out.rd);
        uint32_t avail = ring_avail(rd, wr);
        if (avail >= target || (OUT_CAP - avail) < LA_BLOCK) break;
        /* CAP is a multiple of LA_BLOCK and wr advances by LA_BLOCK: never wraps mid-block. */
        uint32_t w = ring_slot(wr);
        la_render(&g_out.buf[2u * w], LA_BLOCK);
        wr = ring_advance(wr, LA_BLOCK);
        out_store_rel(&g_out.wr, wr);
        done++;
    }
    if (done) out_store_rel(&g_out.blocks_rendered, g_out.blocks_rendered + done);
    return done;
}

uint32_t la_out_prefill(void)
{
    return la_out_pump(0u);
}

uint32_t la_out_read(int16_t *stereo, uint32_t frames)
{
    if (!frames) return 0u;
    uint32_t rd = g_out.rd;
    uint32_t wr = out_load_acq(&g_out.wr);
    uint32_t avail = ring_avail(rd, wr);
    uint32_t take = frames < avail ? frames : avail;
    if (take) {
        if (stereo) {
            uint32_t r = ring_slot(rd);
            uint32_t first = OUT_CAP - r;
            if (first > take) first = take;
            memcpy(stereo, &g_out.buf[2u * r], (size_t)first * 2u * sizeof(int16_t));
            if (take > first) {
                memcpy(stereo + 2u * first, g_out.buf,
                       (size_t)(take - first) * 2u * sizeof(int16_t));
            }
        }
        rd = ring_advance(rd, take);
        out_store_rel(&g_out.rd, rd);
    }
    uint32_t rem = avail - take;
    uint32_t prev_min = out_load_acq(&g_out.min_fill_frames);
    if (rem < prev_min) out_store_rel(&g_out.min_fill_frames, rem);
    if (take < frames) {
        if (stereo) {
            memset(stereo + 2u * take, 0, (size_t)(frames - take) * 2u * sizeof(int16_t));
        }
        out_store_rel(&g_out.underruns, out_load_acq(&g_out.underruns) + 1u);
    }
    return take;
}

int la_out_ui_throttle(void)
{
    uint32_t target = target_frames_checked();
    uint32_t rd = out_load_acq(&g_out.rd);
    uint32_t wr = out_load_acq(&g_out.wr);
    return ring_avail(rd, wr) < (target >> 1);
}

void la_out_stats(la_out_stats_t *out)
{
    if (!out) return;
    uint32_t rd = out_load_acq(&g_out.rd);
    uint32_t wr = out_load_acq(&g_out.wr);
    out->target_frames   = target_frames_checked();
    out->fill_frames     = ring_avail(rd, wr);
    out->min_fill_frames = out_load_acq(&g_out.min_fill_frames);
    out->underruns       = out_load_acq(&g_out.underruns);
    out->blocks_rendered = out_load_acq(&g_out.blocks_rendered);
}

void la_out_stats_reset(void)
{
    uint32_t rd = out_load_acq(&g_out.rd);
    uint32_t wr = out_load_acq(&g_out.wr);
    out_store_rel(&g_out.min_fill_frames, ring_avail(rd, wr));
    out_store_rel(&g_out.underruns, 0u);
}
