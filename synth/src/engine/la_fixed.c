#define LA_TABLES_DEFINE        /* the tables more than one source reads: defined here (la_tables.h) */
#include "la_fixed.h"

uint32_t la_exp2_u32(la_log_t x)
{
    /* Arithmetic right shift gives floor() for negative inputs; we rely on
     * that everywhere (see ADR-0001) and test it. */
    int32_t  i    = x >> 24;
    uint32_t f    = (uint32_t)x & 0x00FFFFFFu;
    uint32_t idx  = f >> 16;                 /* top 8 fraction bits */
    uint32_t frac = (f >> 8) & 0xFFu;        /* next 8 bits for interpolation */
    uint32_t a    = la_exp2_q30[idx];
    uint32_t b    = la_exp2_q30[idx + 1];
    uint32_t v    = a + (((b - a) * frac) >> 8);   /* Q30 in [2^30, 2^31) */
    int32_t  sh   = i - 30;

    if (sh >= 0) {
        if (sh > 1) return 0xFFFFFFFFu;
        return v << sh;
    }
    sh = -sh;
    if (sh >= 32) return 0;
    return v >> sh;
}

la_log_t la_log2_q30(uint32_t v)
{
    if (v == 0) return LA_LOG_FLOOR;
    int32_t  n = 31 - (int32_t)__builtin_clz(v);     /* position of the top bit */
    uint32_t m = v << (31 - n);                       /* normalised to [2^31, 2^32) */
    uint32_t idx  = (m >> 23) & 0xFFu;
    uint32_t frac = (m >> 15) & 0xFFu;
    int32_t  a = la_log2_frac_q24[idx], b = la_log2_frac_q24[idx + 1];
    int32_t  f = a + (((b - a) * (int32_t)frac) >> 8);
    la_log_t r = (la_log_t)(n - 30) * (1 << 24) + f;
    return r < LA_LOG_FLOOR ? LA_LOG_FLOOR : r;
}

#ifdef __PI32V2__
__attribute__((noinline)) uint32_t la_umul_sr(uint32_t a, uint32_t b, uint32_t sh)
{
    return (uint32_t)(((uint64_t)a * b) >> sh);
}

__attribute__((noinline)) int32_t la_smul_sr(int32_t a, int32_t b, uint32_t sh)
{
    return (int32_t)(((int64_t)a * b) >> sh);
}

__attribute__((noinline)) int32_t la_str_loop_mac(int32_t b0, int32_t s0, int32_t b1, int32_t s1)
{
    return (int32_t)(((int64_t)b0 * s0 + (int64_t)b1 * s1 + (1 << 29)) >> 30);
}
#endif
