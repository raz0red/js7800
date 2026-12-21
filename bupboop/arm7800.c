/* An ARM in the cart that runs the game's own code. TEST ONLY; the addresses are placeholders.
 *
 *   $0414 (W) a parameter byte        $0415 (W) call the program with this command
 *   $0414 (R) the next result byte
 *                                     $0415 (R) bit 7: still running
 *
 * A call ends the parameters and starts new results. Commands $80-$FF do neither: an interrupt can make such a call
 * while the main program is sending parameters or reading results.
 *
 * The program is in the game ROM, at the start of a 16K bank of the file:
 *   "ARM7800\0"  load address  size  entry  (32 bits each, low byte first), then the program
 * The chip copies it to its RAM at power-on and calls entry(api, command), api being the structure below.
 *
 * Here: an ARMv6-M (Thumb) interpreter. 512K of RAM at $20000000, the game ROM (flash) at $10000000. Cycles are counted
 * as on a Cortex-M33: loads and stores 1 (2 when the next instruction needs the value is not modelled: loads count 2),
 * taken branches 3, and a miss in the flash cache (16K, 2-way, 8-byte lines, as the RP2350's) MISS cycles. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define RAM_AT   0x20000000u
#define RAM_SIZE 0x80000u
#define ROM_AT   0x10000000u
#define STOP     0xFFFFFFFEu            /* the return address of a call from outside */
#define MISS     50
#define API      RAM_AT                 /* the structure */
#define CPU_RAM  (RAM_AT + 0x1000)      /* 16K */
#define MARIA    (RAM_AT + 0x5000)      /* 16K */
#define PARAM    (RAM_AT + 0x9000)      /* 4K */
#define PROG_MIN (RAM_AT + 0xA000)      /* programs load from here on */

static uint8_t  ram[RAM_SIZE + 8];
static uint8_t *rom;
static uint32_t rom_len, entry, params, bad;
static uint64_t insns, cycles;
static uint32_t tag[2][1024]; static uint8_t lru[1024];
static void mod_reset(void);              /* (the modules: below) */

uint8_t *arm_Rom(uint32_t len) { free(rom); rom = malloc(len + 8); rom_len = rom ? len : 0; return rom; }
uint8_t *arm_CpuRam(void)      { return ram + (CPU_RAM - RAM_AT); }
uint8_t *arm_MariaRam(void)    { return ram + (MARIA - RAM_AT); }
uint32_t arm_Insns(void)       { return (uint32_t)insns; }
uint32_t arm_Bad(void)         { return bad; }
void     arm_Param(uint8_t b)  { if (params < 4096) ram[PARAM - RAM_AT + params++] = b; }

static uint32_t word(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void set(uint32_t a, uint32_t v) { memcpy(ram + (a - RAM_AT), &v, 4); }

/* Maria's window: a pointer into this module's memory, or 0; and where it is */
uint8_t *arm_Window(void)   { uint32_t w = word(ram + 24); return w >= RAM_AT && w < RAM_AT + RAM_SIZE ? ram + (w - RAM_AT) : 0; }
uint32_t arm_WindowAt(void) { return word(ram + 28); }
uint32_t arm_WindowLen(void){ return word(ram + 32); }

/* The next byte of the results the last call left */
static uint32_t result;
uint32_t arm_Result(void)
{
    uint32_t w = word(ram + 36), o = w - RAM_AT + result;
    if (!w || o >= RAM_SIZE) return 0;
    result++;
    return ram[o];
}

int arm_Start(void)
{
    entry = 0; params = 0; bad = 0; mod_reset();
    memset(ram, 0, sizeof ram);
    for (uint32_t at = 0; at + 64 < rom_len; at += 16384) {
        if (memcmp(rom + at, "ARM7800", 8)) continue;
        uint32_t load = word(rom + at + 8), size = word(rom + at + 12);
        if (load < PROG_MIN || load - RAM_AT + size > RAM_SIZE - 4096 || at + 20 + size > rom_len) return 0;
        memcpy(ram + (load - RAM_AT), rom + at + 20, size);
        entry = word(rom + at + 16);
        set(API, ROM_AT); set(API + 4, rom_len); set(API + 8, CPU_RAM); set(API + 12, MARIA); set(API + 16, PARAM);
        return 1;
    }
    return 0;
}

static inline uint8_t *at(uint32_t a, uint32_t n)
{
    uint32_t o = a - RAM_AT;
    if (o < RAM_SIZE) return ram + o;
    o = a - ROM_AT;
    if (o < rom_len && n <= rom_len - o) {
        uint32_t l = o >> 3, s = l & 1023;
        if (tag[0][s] == l + 1) lru[s] = 1;
        else if (tag[1][s] == l + 1) lru[s] = 0;
        else { tag[lru[s]][s] = l + 1; lru[s] ^= 1; cycles += MISS; }
        return rom + o;
    }
    bad++;
    return ram + RAM_SIZE;
}
static inline uint32_t r32(uint32_t a) { return word(at(a & ~3u, 4)); }
static inline uint32_t r16(uint32_t a) { uint8_t *p = at(a, 2); return p[0] | p[1] << 8; }
static inline uint8_t *wr(uint32_t a)  { uint32_t o = a - RAM_AT; if (o < RAM_SIZE) return ram + o; bad++; return ram + RAM_SIZE; }

/* Call the program; returns the cycles it took (0: nothing to run) */
static uint32_t call_entry(uint32_t ep, uint32_t cmd)
{
    if (!ep) return 0;
    uint32_t r[16] = { 0 }, pc, nz = 1, c = 0, v = 0;      /* nz: N and Z from the last result */
    if (cmd < 0x80) { set(API + 20, params); params = result = 0; }
    insns = cycles = 0;
    r[0] = API; r[1] = cmd; r[13] = RAM_AT + RAM_SIZE; r[14] = STOP | 1;
    pc = ep & ~1u;
#define NZ(x)      (nz = (x))
#define ADD(a, b, k) ({ uint32_t a_ = (a), b_ = (b); uint64_t s_ = (uint64_t)a_ + b_ + (k); uint32_t q_ = (uint32_t)s_; c = (uint32_t)(s_ >> 32); v = (~(a_ ^ b_) & (a_ ^ q_)) >> 31; n_ = 0; NZ(q_); q_; })
#define SUB(a, b)  ADD(a, ~(uint32_t)(b), 1)
    uint32_t n_ = 0;                                     /* (N with Z both set cannot happen) */
    (void)n_;
    for (uint32_t left = 200000000u; left; left--) {
        uint32_t o = pc - RAM_AT, op;
        if (o >= RAM_SIZE) {
            if (pc == (STOP & ~1u)) break;
            op = r16(pc);
        } else op = ram[o] | ram[o + 1] << 8;
        pc += 2; insns++; cycles++;
        uint32_t d = op & 7, m = op >> 3 & 7, k = op >> 6 & 31, x = op >> 8 & 7;
        switch (op >> 11) {
        case 0:  if (k) c = r[m] >> (32 - k) & 1; NZ(r[d] = r[m] << k); break;
        case 1:  if (k) { c = r[m] >> (k - 1) & 1; NZ(r[d] = r[m] >> k); } else { c = r[m] >> 31; NZ(r[d] = 0); } break;
        case 2:  { uint32_t q = k ? k : 32; c = (uint32_t)((int64_t)(int32_t)r[m] >> (q - 1)) & 1; NZ(r[d] = (uint32_t)((int64_t)(int32_t)r[m] >> q)); } break;
        case 3:  { uint32_t n = op >> 6 & 7, b = op & 0x400 ? n : r[n]; r[d] = op & 0x200 ? SUB(r[m], b) : ADD(r[m], b, 0); } break;
        case 4:  NZ(r[x] = op & 255); break;
        case 5:  SUB(r[x], op & 255); break;
        case 6:  r[x] = ADD(r[x], op & 255, 0); break;
        case 7:  r[x] = SUB(r[x], op & 255); break;
        case 8:
            if (op & 0x400) {                            /* high registers */
                uint32_t dd = d | (op >> 4 & 8), mm = op >> 3 & 15, b = mm == 15 ? pc + 2 : r[mm];
                switch (op >> 8 & 3) {
                case 0: if (dd == 15) { pc = (pc + 2 + b) & ~1u; cycles += 2; } else r[dd] += b; break;
                case 1: SUB(dd == 15 ? pc + 2 : r[dd], b); break;
                case 2: if (dd == 15) { pc = b & ~1u; cycles += 2; } else r[dd] = b; break;
                case 3: if (op & 0x80) r[14] = pc | 1; pc = b & ~1u; cycles += 2; break;
                }
                break;
            }
            switch (op >> 6 & 15) {
            case 0:  NZ(r[d] &= r[m]); break;
            case 1:  NZ(r[d] ^= r[m]); break;
            case 2:  { uint32_t s = r[m] & 255; if (s) { c = s <= 32 ? r[d] >> (32 - s) & 1 : 0; r[d] = s < 32 ? r[d] << s : 0; } NZ(r[d]); } break;
            case 3:  { uint32_t s = r[m] & 255; if (s) { c = s <= 32 ? r[d] >> (s - 1) & 1 : 0; r[d] = s < 32 ? r[d] >> s : 0; } NZ(r[d]); } break;
            case 4:  { uint32_t s = r[m] & 255; if (s) { if (s > 32) s = 32; int64_t q = (int32_t)r[d]; c = (uint32_t)(q >> (s - 1)) & 1; r[d] = (uint32_t)(q >> s); } NZ(r[d]); } break;
            case 5:  r[d] = ADD(r[d], r[m], c); break;
            case 6:  r[d] = ADD(r[d], ~r[m], c); break;
            case 7:  { uint32_t s = r[m] & 255; if (s) { s &= 31; if (s) r[d] = r[d] >> s | r[d] << (32 - s); c = r[d] >> 31; } NZ(r[d]); } break;
            case 8:  NZ(r[d] & r[m]); break;
            case 9:  r[d] = SUB(0, r[m]); break;
            case 10: SUB(r[d], r[m]); break;
            case 11: ADD(r[d], r[m], 0); break;
            case 12: NZ(r[d] |= r[m]); break;
            case 13: NZ(r[d] *= r[m]); break;
            case 14: NZ(r[d] &= ~r[m]); break;
            case 15: NZ(r[d] = ~r[m]); break;
            }
            break;
        case 9:  r[x] = r32(((pc + 2) & ~3u) + (op & 255) * 4); cycles++; break;
        case 10: case 11: {
            uint32_t a = r[m] + r[op >> 6 & 7];
            switch (op >> 9 & 7) {
            case 0: memcpy(wr(a & ~3u), &r[d], 4); break;
            case 1: { uint8_t *p = wr(a & ~1u); p[0] = (uint8_t)r[d]; p[1] = (uint8_t)(r[d] >> 8); } break;
            case 2: *wr(a) = (uint8_t)r[d]; break;
            case 3: r[d] = (uint32_t)(int8_t)*at(a, 1); cycles++; break;
            case 4: r[d] = r32(a); cycles++; break;
            case 5: r[d] = r16(a); cycles++; break;
            case 6: r[d] = *at(a, 1); cycles++; break;
            case 7: r[d] = (uint32_t)(int16_t)r16(a); cycles++; break;
            }
            break; }
        case 12: memcpy(wr((r[m] + k * 4) & ~3u), &r[d], 4); break;
        case 13: r[d] = r32(r[m] + k * 4); cycles++; break;
        case 14: *wr(r[m] + k) = (uint8_t)r[d]; break;
        case 15: r[d] = *at(r[m] + k, 1); cycles++; break;
        case 16: { uint8_t *p = wr(r[m] + k * 2); p[0] = (uint8_t)r[d]; p[1] = (uint8_t)(r[d] >> 8); } break;
        case 17: r[d] = r16(r[m] + k * 2); cycles++; break;
        case 18: memcpy(wr(r[13] + (op & 255) * 4), &r[x], 4); break;
        case 19: r[x] = r32(r[13] + (op & 255) * 4); cycles++; break;
        case 20: r[x] = ((pc + 2) & ~3u) + (op & 255) * 4; break;
        case 21: r[x] = r[13] + (op & 255) * 4; break;
        case 22: case 23:
            if ((op & 0xFF00) == 0xB000) { r[13] += op & 0x80 ? -(op & 127) * 4 : (op & 127) * 4; break; }
            if ((op & 0xFE00) == 0xB400) {               /* push */
                if (op & 0x100) { r[13] -= 4; memcpy(wr(r[13]), &r[14], 4); cycles++; }
                for (int i = 7; i >= 0; i--) if (op >> i & 1) { r[13] -= 4; memcpy(wr(r[13]), &r[i], 4); cycles++; }
                break;
            }
            if ((op & 0xFE00) == 0xBC00) {               /* pop */
                for (int i = 0; i < 8; i++) if (op >> i & 1) { r[i] = r32(r[13]); r[13] += 4; cycles++; }
                if (op & 0x100) { pc = r32(r[13]) & ~1u; r[13] += 4; cycles += 3; }
                break;
            }
            switch (op >> 6) {
            case 0x2C8: r[d] = (uint32_t)(int16_t)r[m]; break;
            case 0x2C9: r[d] = (uint32_t)(int8_t)r[m]; break;
            case 0x2CA: r[d] = r[m] & 0xFFFF; break;
            case 0x2CB: r[d] = r[m] & 0xFF; break;
            case 0x2E8: r[d] = __builtin_bswap32(r[m]); break;
            case 0x2E9: r[d] = (r[m] & 0xFF00FF) << 8 | (r[m] >> 8 & 0xFF00FF); break;
            case 0x2FC: break;                           /* nop and other hints */
            default: bad++; return 0;
            }
            break;
        case 24: for (int i = 0; i < 8; i++) if (op >> i & 1) { memcpy(wr(r[x]), &r[i], 4); r[x] += 4; cycles++; } break;
        case 25: { uint32_t a = r[x]; for (int i = 0; i < 8; i++) if (op >> i & 1) { r[i] = r32(a); a += 4; cycles++; } if (!(op >> x & 1)) r[x] = a; } break;
        case 26: case 27: {
            uint32_t t, n = nz >> 31, z = !nz;
            switch (op >> 8 & 15) {
            case 0: t = z; break;        case 1: t = !z; break;       case 2: t = c; break;            case 3: t = !c; break;
            case 4: t = n; break;        case 5: t = !n; break;       case 6: t = v; break;            case 7: t = !v; break;
            case 8: t = c && !z; break;  case 9: t = !c || z; break;  case 10: t = n == v; break;      case 11: t = n != v; break;
            case 12: t = !z && n == v; break; case 13: t = z || n != v; break;
            default: bad++; return 0;
            }
            if (t) { pc += 2 + (uint32_t)(int8_t)op * 2; cycles += 2; }
            break; }
        case 28: pc += 2 + (uint32_t)((int32_t)(op << 21) >> 20); cycles += 2; break;
        case 30: {                                       /* bl (32 bits) */
            uint32_t lo = r16(pc), s = op >> 10 & 1, i1 = !((lo >> 13 & 1) ^ s), i2 = !((lo >> 11 & 1) ^ s);
            if ((lo & 0xD000) != 0xD000) { bad++; return 0; }
            uint32_t off = (s ? 0xFF000000u : 0) | i1 << 23 | i2 << 22 | (op & 1023) << 12 | (lo & 2047) << 1;
            pc += 2; r[14] = pc | 1; pc += off; cycles += 3;
            break; }
        default: bad++; return 0;
        }
    }
    return cycles ? (uint32_t)cycles : 1;
}

/* Modules: code the game loads from its own ROM, and unloads, while it runs (as the sound chip's driver slots, the same
 * image and trailer: shooter_arm tools/reloc.mjs). The main program stays; up to MOD_N modules more, in the module RAM
 * (MOD_POOL bytes from MOD_AT), each wherever it fits, moved there by its relocations. Its own commands:
 *   $70 bank, m   load the module at the start of 16K bank 'bank' of the ROM into module slot m, then call it with 3 (reset)
 *   $71 m         unload slot m: no more calls; its RAM zeroed; Maria's window dropped if it was the module's
 *   $72 m         the commands from now on go to module m ($FF: the main program)
 * Their result: status (0 done, 1 no room, 2 no module there, 3 bad slot), the module's size in K (its image and RAM),
 * its relocations (16 bits), the cycles the load took (32 bits: copying, patching, clearing; as the chip would). */
#define MOD_N    4
#define MOD_AT   (RAM_AT + 0x40000u)
#define MOD_POOL 0x38000u                        /* (224K: up to $20078000; the stack above it) */
static struct { uint32_t base, span, entry; } mods[MOD_N];
static int      target = -1;
static uint8_t  mres[12];
#define MRES     (RAM_AT + 0x9F00u)              /* (the result, where the caller reads it) */
static void mod_reset(void) { memset(mods, 0, sizeof mods); target = -1; }

static uint32_t mod_alloc(int m, uint32_t need)
{
    need = (need + 255) & ~255u;
    for (uint32_t at = MOD_AT; at + need <= MOD_AT + MOD_POOL; ) {
        uint32_t next = at;
        for (int i = 0; i < MOD_N; i++)
            if (i != m && mods[i].entry && mods[i].base < at + need && at < mods[i].base + mods[i].span && mods[i].base + mods[i].span > next)
                next = mods[i].base + mods[i].span;
        if (next == at) return at;
        at = next;
    }
    return 0;
}
static uint32_t mod_unload(int m)
{
    if (!mods[m].entry) return 0;
    if (word(ram + 24) >= mods[m].base && word(ram + 24) < mods[m].base + mods[m].span) set(API + 24, 0);   /* (its window) */
    memset(ram + (mods[m].base - RAM_AT), 0, mods[m].span);
    uint32_t c = mods[m].span / 4;                   /* (zeroing: a word a cycle) */
    mods[m].entry = 0;
    if (target == m) target = -1;
    return c;
}
static uint32_t mod_load(int m, uint32_t bank, uint32_t *nrel_out, uint32_t *k_out)
{
    uint32_t at = bank * 16384u, c = mod_unload(m);
    if (at + 64 > rom_len || memcmp(rom + at, "ARM7800", 8)) { mres[0] = 2; return c; }
    uint32_t load = word(rom + at + 8), size = word(rom + at + 12), ep = word(rom + at + 16);
    if (at + 20 + size > rom_len || size < 16 || memcmp(rom + at + 20 + size - 4, "DRV1", 4)) { mres[0] = 2; return c; }
    const uint8_t *p = rom + at + 20;
    uint32_t n = word(p + size - 16), need = word(p + size - 12), prog = size - n * 4 - 16;
    if (n * 4 + 16 > size) { mres[0] = 2; return c; }
    uint32_t base = mod_alloc(m, prog + need);
    if (!base) { mres[0] = 1; return c; }
    uint8_t *d = ram + (base - RAM_AT);
    memcpy(d, p, prog);
    memset(d + prog, 0, need);
    uint32_t delta = base - load;
    for (uint32_t i = 0; i < n; i++) {               /* (moved: every address word of its own) */
        uint32_t o = word(p + prog + i * 4);
        if (o + 4 <= prog) { uint32_t w = word(d + o) + delta; memcpy(d + o, &w, 4); }
    }
    mods[m].base = base; mods[m].span = (prog + need + 255) & ~255u; mods[m].entry = ep + delta;
    *nrel_out = n; *k_out = (prog + need + 1023) / 1024;
    mres[0] = 0;
    return c + prog / 4 * 2 + n * 4 + need / 4;      /* (copying from flash, patching, clearing) */
}

uint32_t arm_Call(uint32_t cmd)
{
    if (cmd >= 0x70 && cmd <= 0x72) {
        const uint8_t *q = ram + (PARAM - RAM_AT);
        uint32_t n = params, c = 0, nrel = 0, k = 0;
        params = result = 0;
        memset(mres, 0, sizeof mres);
        if (cmd == 0x70) { if (n < 2 || q[1] >= MOD_N) mres[0] = 3; else c = mod_load(q[1], q[0], &nrel, &k); }
        else if (cmd == 0x71) { if (n < 1 || q[0] >= MOD_N) mres[0] = 3; else c = mod_unload(q[0]); }
        else { if (n < 1 || (q[0] >= MOD_N && q[0] != 0xFF)) mres[0] = 3; else target = q[0] == 0xFF ? -1 : q[0]; }
        mres[1] = (uint8_t)k; mres[2] = (uint8_t)nrel; mres[3] = (uint8_t)(nrel >> 8);
        mres[4] = (uint8_t)c; mres[5] = (uint8_t)(c >> 8); mres[6] = (uint8_t)(c >> 16); mres[7] = (uint8_t)(c >> 24);
        memcpy(ram + (MRES - RAM_AT), mres, sizeof mres); set(API + 36, MRES);
        if (cmd == 0x70 && mres[0] == 0) { uint32_t t = target; target = q[1]; c += call_entry(mods[q[1]].entry, 3); target = (int)t; }
        insns = 0; cycles = c;
        return c ? c : 1;
    }
    return call_entry(target >= 0 && mods[target].entry ? mods[target].entry : entry, cmd);
}

/* The results' place (for a caller in this module: the sound chip's driver) */
uint8_t *arm_ResultPtr(void) { uint32_t w = word(ram + 36); return w && w - RAM_AT < RAM_SIZE ? ram + (w - RAM_AT) : ram; }
