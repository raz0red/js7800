/* Wavetable oscillators. Phase is a uint32_t where 2^32 is one cycle. */
#ifndef LA_OSC_H
#define LA_OSC_H

#include "la_fixed.h"

/* Pick the saw mip level for a phase increment given as log2(inc) in Q8.24. */
static inline uint32_t la_osc_octave(la_log_t log_inc)
{
    int32_t k = (log_inc - LA_LOG2_INC_C0_Q24) >> 24;
    if (k < 0) k = 0;
    if (k >= (int32_t)LA_SAW_OCTAVES) k = (int32_t)LA_SAW_OCTAVES - 1;
    return (uint32_t)k;
}

/* Linear-interpolated read of a 1024-point Q15 table. */
static inline int32_t la_table_read(const int16_t *t, uint32_t phase)
{
    uint32_t idx  = phase >> (32u - LA_SAW_LEN_BITS);
    int32_t  frac = (int32_t)((phase >> (32u - LA_SAW_LEN_BITS - 8u)) & 0xFFu);
    int32_t  a    = t[idx];
    int32_t  b    = t[(idx + 1u) & (LA_SAW_LEN - 1u)];
    return a + (((b - a) * frac) >> 8);
}

static inline int32_t la_saw_read(uint32_t phase, uint32_t octave)
{
    return la_table_read(la_saw_tables[octave], phase);
}

static inline int32_t la_sine_read(uint32_t phase)
{
    return la_table_read(la_sine_q15, phase);
}

#endif
