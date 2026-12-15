#include "la_env.h"

static void seg_begin(la_env_t *e, la_log_t target, uint16_t ticks)
{
    if (ticks == 0) ticks = 1;
    e->target = target;
    e->ticks  = ticks;
    e->inc    = (target - e->level) / (la_log_t)ticks;   /* slow path */
}

void la_env_start(la_env_t *e, const la_envp_t *p)
{
    e->level = p->start;
    e->seg   = 0;
    e->amp_mode = 0;
    seg_begin(e, p->target[0], p->time[0]);
    if (p->amp_attack) {
        /* Linear amplitude ramp from the start level to the first target. */
        uint16_t ticks = p->time[0] ? p->time[0] : 1;
        e->amp_mode = 1;
        e->amp      = (int32_t)la_gain_q30(p->start);
        e->amp_inc  = ((int32_t)la_gain_q30(p->target[0]) - e->amp) / (int32_t)ticks;   /* slow path */
    }
}

void la_env_release(la_env_t *e, const la_envp_t *p)
{
    if (e->seg == LA_ENV_SEG_OFF || e->seg == (uint8_t)(p->n + 1)) return;
    e->seg = (uint8_t)(p->n + 1);
    e->amp_mode = 0;
    if (p->rel_slope > 0) {
        /* fixed-slope release: duration depends on the current level */
        int64_t span = (int64_t)e->level - p->rel_target;
        int64_t ticks = span > 0 ? (span + p->rel_slope - 1) / p->rel_slope : 1;   /* slow path */
        seg_begin(e, p->rel_target, (uint16_t)(ticks > 65000 ? 65000 : (ticks < 1 ? 1 : ticks)));
    } else {
        seg_begin(e, p->rel_target, p->rel_time);
    }
}

la_log_t la_env_tick(la_env_t *e, const la_envp_t *p)
{
    if (e->seg == LA_ENV_SEG_OFF) return e->level;
    if (e->seg == p->n) return e->level;                 /* sustain hold */

    if (e->amp_mode) {
        e->amp  += e->amp_inc;
        e->level = la_log2_q30((uint32_t)(e->amp < 0 ? 0 : e->amp));
    } else {
        e->level += e->inc;
    }
    if (--e->ticks == 0) {
        e->level = e->target;
        e->amp_mode = 0;
        if (e->seg == (uint8_t)(p->n + 1)) {
            e->seg = LA_ENV_SEG_OFF;
        } else {
            e->seg++;
            if (e->seg < p->n) seg_begin(e, p->target[e->seg], p->time[e->seg]);
            else if (p->loop) { e->seg = 0; e->level = p->start; seg_begin(e, p->target[0], p->time[0]); }
            else if (p->end_at_sustain) e->seg = LA_ENV_SEG_OFF;
        }
    }
    return e->level;
}

la_log_t la_env_tick_shift(la_env_t *e, const la_envp_t *p, la_log_t shift)
{
    if (e->seg == LA_ENV_SEG_OFF) return e->level;
    if (e->seg == p->n) {                                  /* sustain hold */
        if (e->ticks) {
            e->level += e->inc;
            if (--e->ticks == 0) e->level = e->target;
        } else if (shift != e->applied) {
            e->applied = shift;
            seg_begin(e, p->target[p->n - 1] + shift, LA_ENV_SUSTAIN_RAMP);
        }
        return e->level;
    }
    e->level += e->inc;
    if (--e->ticks == 0) {
        e->level = e->target;
        if (e->seg == (uint8_t)(p->n + 1)) {
            e->seg = LA_ENV_SEG_OFF;
        } else {
            e->seg++;
            if (e->seg < p->n) { e->applied = shift; seg_begin(e, p->target[e->seg] + shift, p->time[e->seg]); }
            else if (p->loop) { e->seg = 0; e->applied = shift; e->level = p->start + shift; seg_begin(e, p->target[0] + shift, p->time[0]); }
            else if (p->end_at_sustain) e->seg = LA_ENV_SEG_OFF;
            else e->ticks = 0;
        }
    }
    return e->level;
}
