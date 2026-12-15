/* Multi-segment envelope running in the Q8.24 log domain, one step per
 * control tick. A linear ramp here is exponential in the linear domain,
 * which is the LA behaviour for amplitude, cutoff and pitch alike.
 *
 * Shape: start -> target[0] (time[0]) -> ... -> target[n-1] (time[n-1]),
 * hold at target[n-1] while the key is down, then -> rel_target (rel_time).
 * The MT-32 TVA/TVF envelopes have n = 4, the pitch envelope n = 3.
 */
#ifndef LA_ENV_H
#define LA_ENV_H

#include "la_fixed.h"

#define LA_ENV_MAX_SEG 4

typedef struct {
    la_log_t start;
    la_log_t target[LA_ENV_MAX_SEG];
    uint16_t time[LA_ENV_MAX_SEG];     /* control ticks, >= 1 */
    la_log_t rel_target;
    uint16_t rel_time;
    uint8_t  n;                        /* segments before sustain, 1..4 */
    uint8_t  amp_attack;               /* first segment ramps linearly in amplitude */
    uint8_t  end_at_sustain;           /* reaching sustain ends the envelope (TVA sustain level 0) */
    la_log_t rel_slope;                /* > 0: release falls at this rate per tick instead of in rel_time */
    uint8_t  loop;                     /* GM hybrid: reaching sustain restarts from start while the key is down */
} la_envp_t;

enum { LA_ENV_SEG_OFF = 0xFF };

typedef struct {
    la_log_t level;
    la_log_t target;
    la_log_t inc;
    uint16_t ticks;
    uint8_t  seg;        /* 0..n-1 ramping, n = sustain, n+1 = release, OFF */
    uint8_t  amp_mode;   /* current segment runs in the amplitude domain */
    int32_t  amp;        /* Q30 amplitude while amp_mode */
    int32_t  amp_inc;
    la_log_t applied;    /* level shift (volume terms) in effect for the current target */
} la_env_t;

void     la_env_start(la_env_t *e, const la_envp_t *p);
void     la_env_release(la_env_t *e, const la_envp_t *p);
la_log_t la_env_tick(la_env_t *e, const la_envp_t *p);
/* TVA: targets move by `shift` (volume terms of A_base). A new segment takes
 * the current shift; a segment in progress keeps its target; while holding
 * sustain a changed shift is reached by a fixed ramp of LA_ENV_SUSTAIN_RAMP
 * ticks (spec 2.12). */
#define LA_ENV_SUSTAIN_RAMP 5
la_log_t la_env_tick_shift(la_env_t *e, const la_envp_t *p, la_log_t shift);

static inline int la_env_active(const la_env_t *e)                       { return e->seg != LA_ENV_SEG_OFF; }
static inline int la_env_releasing(const la_env_t *e, const la_envp_t *p) { return e->seg == (uint8_t)(p->n + 1); }
static inline int la_env_sustaining(const la_env_t *e, const la_envp_t *p){ return e->seg == p->n; }

#endif
