#include <string.h>
#include "mt32_sysex.h"
#include "la.h"
#include "la_internal.h"

const char *mt32_region_name(uint32_t lin)
{
    if (lin >= MT32_ADDR_PATCH_TEMP && lin < MT32_ADDR_RHYTHM_SETUP)                            return "patch temp";
    if (lin >= MT32_ADDR_RHYTHM_SETUP && lin < MT32_ADDR_RHYTHM_SETUP + LA_RHYTHM_KEYS * 4)       return "rhythm setup";
    if (lin >= MT32_ADDR_TIMBRE_TEMP && lin < MT32_ADDR_TIMBRE_TEMP + 8 * 256)                    return "timbre temp";
    if (lin >= MT32_ADDR_PATCH_MEMORY && lin < MT32_ADDR_PATCH_MEMORY + LA_PATCHES * 8)           return "patch memory";
    if (lin >= MT32_ADDR_TIMBRE_MEMORY && lin < MT32_ADDR_TIMBRE_MEMORY + LA_MEM_TIMBRES * 256)   return "timbre memory";
    if (lin >= MT32_ADDR_SYSTEM && lin < MT32_ADDR_SYSTEM + LA_SYSTEM_SIZE)                       return "system";
    if (lin >= MT32_ADDR_DISPLAY && lin < MT32_ADDR_DISPLAY + MT32_DISPLAY_LEN)                   return "display";
    if (lin == MT32_ADDR_RESET)                                                                   return "reset";
    return "unknown";
}

typedef struct {
    uint32_t part_dirty;       /* bit per part: patch temp timbre fields written */
    uint64_t timbre_dirty;     /* bit per memory timbre */
    uint8_t  system_dirty;
    uint8_t  display_dirty;
    uint8_t  reset;
    uint32_t unknown;
    uint32_t first_unknown;
} effects_t;

static void write_byte(uint32_t lin, uint8_t v, effects_t *fx)
{
    if (lin >= MT32_ADDR_PATCH_TEMP && lin < MT32_ADDR_RHYTHM_SETUP) {
        uint32_t off = lin - MT32_ADDR_PATCH_TEMP;
        la_mem_patch_temp()[off] = v;
        if ((off % LA_PATCH_TEMP_STRIDE) < 2) fx->part_dirty |= 1u << (off / LA_PATCH_TEMP_STRIDE);
    } else if (lin >= MT32_ADDR_RHYTHM_SETUP && lin < MT32_ADDR_RHYTHM_SETUP + LA_RHYTHM_KEYS * 4) {
        la_mem_rhythm_setup()[lin - MT32_ADDR_RHYTHM_SETUP] = v;
    } else if (lin >= MT32_ADDR_TIMBRE_TEMP && lin < MT32_ADDR_TIMBRE_TEMP + 8 * 256) {
        la_mem_timbre_temp()[lin - MT32_ADDR_TIMBRE_TEMP] = v;
    } else if (lin >= MT32_ADDR_PATCH_MEMORY && lin < MT32_ADDR_PATCH_MEMORY + LA_PATCHES * 8) {
        la_mem_patch_memory()[lin - MT32_ADDR_PATCH_MEMORY] = v;
    } else if (lin >= MT32_ADDR_TIMBRE_MEMORY && lin < MT32_ADDR_TIMBRE_MEMORY + LA_MEM_TIMBRES * 256) {
        uint32_t off = lin - MT32_ADDR_TIMBRE_MEMORY;
        la_mem_timbre_memory()[off] = v;
        fx->timbre_dirty |= (uint64_t)1 << (off / 256);
    } else if (lin >= MT32_ADDR_SYSTEM && lin < MT32_ADDR_SYSTEM + LA_SYSTEM_SIZE) {
        la_mem_system()[lin - MT32_ADDR_SYSTEM] = v;
        fx->system_dirty = 1;
    } else if (lin >= MT32_ADDR_DISPLAY && lin < MT32_ADDR_DISPLAY + MT32_DISPLAY_LEN) {
        la_internal_display()[lin - MT32_ADDR_DISPLAY] = (char)(v >= 32 && v < 127 ? v : ' ');
        fx->display_dirty = 1;
    } else if (lin == MT32_ADDR_RESET) {
        fx->reset = 1;
    } else {
        if (!fx->unknown) fx->first_unknown = lin;
        fx->unknown++;
    }
}

static void apply_effects(const effects_t *fx)
{
    if (fx->reset) {
        la_reset_all();
        la_internal_trace(LA_TRACE_RESET, MT32_ADDR_RESET, 0);
        return;
    }
    if (fx->timbre_dirty) {
        /* Parts whose patch temp points at a rewritten memory timbre reload it. */
        for (uint8_t p = 0; p < 8; p++) {
            const uint8_t *pt = la_mem_patch_temp() + p * LA_PATCH_TEMP_STRIDE;
            if ((pt[LA_PATCH_TIMBRE_GROUP] & 3) == 2 && (fx->timbre_dirty & ((uint64_t)1 << (pt[LA_PATCH_TIMBRE_NUM] & 63))))
                la_part_refresh_timbre(p);
        }
    }
    for (uint8_t p = 0; p < 8; p++)
        if (fx->part_dirty & (1u << p)) la_part_refresh_timbre(p);
    if (fx->system_dirty) la_system_changed();
    if (fx->display_dirty) {
        char *disp = la_internal_display();
        for (int i = 0; i < MT32_DISPLAY_LEN; i++)
            if (disp[i] == '\0') disp[i] = ' ';
        disp[MT32_DISPLAY_LEN] = '\0';
        la_internal_trace(LA_TRACE_DISPLAY, MT32_ADDR_DISPLAY, MT32_DISPLAY_LEN);
    }
    if (fx->unknown) la_internal_trace(LA_TRACE_UNKNOWN_ADDR, fx->first_unknown, fx->unknown);
}

/* GS bulk dump (reference side): every parameter byte travels as two nibbles,
 * high first; the address counts nibbles (n = mid x 128 + low).
 * 48: system (bytes 0x00-0x47) and 16 part blocks of 0x70 bytes from byte 0x48
 * (block x as the low digit of 40 1x: 0 = part 10). A byte applies when its low
 * nibble arrives, so a parameter may span two packets. */
static uint8_t g_bulk_hi[0x48 + 16 * 0x70];

static void bulk_part_byte(uint8_t blk, uint8_t off, uint8_t v)
{
    uint8_t part = blk == 0 ? 9 : (blk <= 9 ? (uint8_t)(blk - 1) : blk);
    static const uint8_t map[0x28] = {
        0x00, 0x01, LA_GS_PART_RXFLAGS, 0xFF, 0x02, LA_GS_PART_MODE, 0x16, 0xFF,   /* 00-07 (07 fine tune in Hz: not modelled) */
        0x19, 0x1C, 0x1A, 0x1B, 0x1D, 0x1E, 0x21, 0x22,                           /* 08-0F */
        0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37,                           /* 10-17 tone modify 1-8 */
        0xFF, 0xFF,                                                               /* 18-19 */
        LA_GS_PART_SCALE + 0, LA_GS_PART_SCALE + 1, LA_GS_PART_SCALE + 2, LA_GS_PART_SCALE + 3,
        LA_GS_PART_SCALE + 4, LA_GS_PART_SCALE + 5, LA_GS_PART_SCALE + 6, LA_GS_PART_SCALE + 7,
        LA_GS_PART_SCALE + 8, LA_GS_PART_SCALE + 9, LA_GS_PART_SCALE + 10, LA_GS_PART_SCALE + 11,   /* 1A-25 scale tuning */
        0xFF, 0xFF,                                                               /* 26-27 CC1/CC2 numbers */
    };
    if (off < 0x28) { if (map[off] != 0xFF) la_internal_gs_part(part, map[off], v); }
    else if (off == 0x2D) la_internal_gs_part(part, LA_GS_PART_MOD_PITCH, v);   /* 40 2x 04: mod -> LFO1 pitch */
}

static void gs_bulk48(uint32_t n0, const uint8_t *d, size_t nd)
{
    for (size_t i = 0; i < nd; i++) {
        uint32_t ni = n0 + (uint32_t)i, bi = ni >> 1;
        if (bi >= sizeof g_bulk_hi) break;
        if (!(ni & 1)) { g_bulk_hi[bi] = d[i] & 15; continue; }
        uint8_t v = (uint8_t)((g_bulk_hi[bi] << 4) | (d[i] & 15));
        if (bi < 0x48) {                                           /* system */
            if (bi == 0x02) {
                la_mem_system()[LA_SYS_MASTER_VOLUME] = (uint8_t)(((uint32_t)(v & 0x7F) * 100u) / 127u);
                la_internal_gm_master(v & 0x7F);
                la_system_changed();
            } else if (bi >= 0x08 + 0x30 && bi <= 0x08 + 0x3F) {
                la_internal_gs_fx((uint8_t)(bi - 0x08), v & 0x7F);  /* 40 01 30-3F */
            }
        } else {
            uint32_t r = bi - 0x48;
            bulk_part_byte((uint8_t)(r / 0x70), (uint8_t)(r % 0x70), v & 0x7F);
        }
    }
}

/* 49 hh 00: drum setup, one 64-key half of one array per message (hh: array x 2 + half,
 * map 2 = hh + 0x10); must start at the half's first key */
static void gs_bulk49(uint8_t hh, uint8_t low, const uint8_t *d, size_t nd)
{
    if (low != 0) return;
    uint8_t map = (hh >> 4) & 1, arr = (uint8_t)((hh & 0x0F) >> 1), half = hh & 1;
    if (arr > 6) return;                                           /* 0E: kit name */
    for (size_t i = 0; i + 1 < nd && i / 2 < 64; i += 2)
        la_internal_gs_drum(map, arr, (uint8_t)(half * 64 + i / 2), (uint8_t)(((d[i] & 15) << 4) | (d[i + 1] & 15)));
}

/* GS (model 0x42) subset: reset, master volume, reverb/chorus parameters,
 * part parameters, bulk dumps. */
static void gs_sysex(const uint8_t *m, size_t len)
{
    if (len < 11 || m[4] != MT32_CMD_DT1) return;
    uint32_t sum = 0;
    for (size_t i = 5; i < len - 1; i++) sum += m[i];
    if (sum & 0x7F) { la_internal_trace(LA_TRACE_BAD_CHECKSUM, 0x42, (uint32_t)len); return; }
    uint8_t a = m[5], b = m[6], c = m[7];
    const uint8_t *d = m + 8;
    if (a == 0x48 || a == 0x49) {
        size_t nd = len - 10;
        if (nd >= 132) return;                                     /* (reference side: discarded) */
        if (a == 0x48) gs_bulk48((uint32_t)b * 128u + c, d, nd);
        else gs_bulk49(b, c, d, nd);
        la_internal_trace(LA_TRACE_DT1, 0x48, (uint32_t)nd);
        return;
    }
    if (a == 0x40 && b == 0x00 && c == 0x7F) {           /* GS reset */
        la_gs_reset();
        la_internal_trace(LA_TRACE_RESET, 0x42, 0);
    } else if (a == 0x40 && b == 0x00 && c == 0x04) {    /* master volume 0..127 */
        la_mem_system()[LA_SYS_MASTER_VOLUME] = (uint8_t)(((uint32_t)(d[0] & 0x7F) * 100u) / 127u);
        la_internal_gm_master(d[0] & 0x7F);
        la_system_changed();
    } else if (a == 0x40 && b == 0x01 && c >= 0x30 && c <= 0x3F) {   /* reverb / chorus */
        for (size_t i = 0; 8 + i < len - 2 && c + i <= 0x3F; i++) la_internal_gs_fx((uint8_t)(c + i), d[i]);
    } else if (a == 0x40 && (b & 0xF0) == 0x10) {       /* part parameters */
        uint8_t blk = b & 0x0F;                          /* 0 = ch10, 1..9 = ch1..9, A..F = ch11..16 */
        uint8_t part = blk == 0 ? 9 : (blk <= 9 ? blk - 1 : blk);
        for (size_t i = 0; 8 + i < len - 2 && c + i <= 0x7F; i++) la_internal_gs_part(part, (uint8_t)(c + i), d[i] & 0x7F);
    }
    la_internal_trace(LA_TRACE_DT1, 0x42, (uint32_t)(len - 10));
}

/* SC-55/GS display SysEx (model 0x45): F0 41 dev 45 12 10 00 <off> <ASCII...> sum F7 */
static void sc55_sysex(const uint8_t *m, size_t len)
{
    if (len < 11 || m[4] != MT32_CMD_DT1) return;
    uint32_t sum = 0;
    for (size_t i = 5; i < len - 1; i++) sum += m[i];
    if (sum & 0x7F) { la_internal_trace(LA_TRACE_BAD_CHECKSUM, 0x45, (uint32_t)len); return; }
    if (la_get_mode() != LA_MODE_GM && !la_get_mode_lock()) la_set_mode(LA_MODE_GM);
    uint8_t a = m[5], b = m[6], c = m[7];
    size_t nd = len - 10;
    if (a == 0x10 && b == 0x00 && c < SC55_DISPLAY_LEN) {
        char *disp = la_internal_display();
        if (c == 0) {
            size_t n = nd > SC55_DISPLAY_LEN ? SC55_DISPLAY_LEN : nd;
            for (size_t i = 0; i < n; i++) {
                uint8_t ch = m[8 + i] & 0x7F;
                disp[i] = (char)(ch >= 32 && ch < 127 ? ch : ' ');
            }
            disp[n] = '\0';
        } else {
            size_t old = strlen(disp);
            for (size_t i = old; i < c; i++) disp[i] = ' ';
            size_t end = c + nd;
            if (end > SC55_DISPLAY_LEN) end = SC55_DISPLAY_LEN;
            for (size_t i = c; i < end; i++) {
                uint8_t ch = m[8 + (i - c)] & 0x7F;
                disp[i] = (char)(ch >= 32 && ch < 127 ? ch : ' ');
            }
            if (end > old) disp[end] = '\0';
        }
        la_internal_trace(LA_TRACE_DISPLAY, 0x100000u | c, (uint32_t)nd);
        return;
    }
    la_internal_trace(LA_TRACE_DT1, 0x45, (uint32_t)nd);
}

void mt32_sysex(const uint8_t *m, size_t len)
{
    if (len < 6 || m[0] != 0xF0 || m[len - 1] != 0xF7) return;
    /* Universal non-realtime: GM System On (7E 7F 09 01) */
    if (m[1] == 0x7E && len >= 6 && m[3] == 0x09) {
        if (m[4] == 0x01) {
            if (la_get_mode() != LA_MODE_GM && la_get_mode_lock()) return;
            la_gs_reset();
            la_internal_trace(LA_TRACE_RESET, 0x7E, 0);
        }
        return;
    }
    /* Universal realtime: master volume (7F 7F 04 01 ll mm) */
    if (m[1] == 0x7F && len >= 8 && m[3] == 0x04 && m[4] == 0x01) {
        la_mem_system()[LA_SYS_MASTER_VOLUME] = (uint8_t)(((uint32_t)(m[6] & 0x7F) * 100u) / 127u);
        la_internal_gm_master(m[6] & 0x7F);
        la_system_changed();
        return;
    }
    if (m[1] == MT32_ID_ROLAND && m[3] == 0x42) {
        if (la_get_mode() != LA_MODE_GM && la_get_mode_lock()) return;
        gs_sysex(m, len);
        return;
    }
    if (m[1] == MT32_ID_ROLAND && m[3] == SC55_ID_MODEL) { sc55_sysex(m, len); return; }
    /* F0 41 dev 16 cmd a b c data... sum F7 */
    if (len < 10 || m[1] != MT32_ID_ROLAND || m[3] != MT32_ID_MODEL) {
        la_internal_trace(LA_TRACE_NOT_FOR_US, 0, (uint32_t)len);
        return;
    }
    if (la_get_mode() != LA_MODE_MT32) {
        if (la_get_mode_lock()) return;
        la_set_mode(LA_MODE_MT32);   /* MT-32 data: switch back to clean MT-32 state */
        la_reset_all();
    }
    uint8_t cmd = m[4];
    uint32_t lin = mt32_addr_linear(m[5], m[6], m[7]);
    const uint8_t *data = m + 8;
    size_t ndata = len - 10;                   /* excludes checksum and F7 */

    uint32_t sum = 0;
    for (size_t i = 5; i < len - 1; i++) sum += m[i];   /* address + data + checksum */
    if (sum & 0x7F) {
        la_internal_trace(LA_TRACE_BAD_CHECKSUM, lin, (uint32_t)ndata);
        return;
    }

    if (cmd == MT32_CMD_RQ1) {
        la_internal_trace(LA_TRACE_RQ1_IGNORED, lin, (uint32_t)ndata);
        return;
    }
    if (cmd != MT32_CMD_DT1) return;

    effects_t fx;
    memset(&fx, 0, sizeof fx);
    for (size_t i = 0; i < ndata; i++) write_byte(lin + (uint32_t)i, data[i] & 0x7F, &fx);
    la_internal_trace(LA_TRACE_DT1, lin, (uint32_t)ndata);
    apply_effects(&fx);
}
