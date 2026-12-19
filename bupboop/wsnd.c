/* The Williams sound board (Robotron's: video_sound_rom_3), as a driver the game uploads to the cart's sound chip.
 *
 * The board: a 6808 at 3.579545 MHz / 4, RAM $0000-$007F, a 6821 PIA at $0400 (port A: the DAC; port B: the sound
 * command, CB1 its strobe -> IRQ), the ROM at $F000 (mirrored $B000-$FFFF). Ported from tools/sndboard.mjs and
 * tools/m6800.mjs (the model the recordings were made with).
 *
 * Commands (the chip's driver interface, js7800 bupboop/empty32_glue.c):
 *   1  sound n (parameter: n): the main board's $3F, then ~n & $3F, as RRS22 SNDOUT
 *   2  render (parameters: samples, rate; 16 bits each, low byte first): the DAC, averaged over each sample, without its
 *      DC (the board's output is AC coupled), as 16-bit samples; the result points at them
 *   3  reset: quiet
 *   (sound n with bit 7 set: run n & $7F, a sequence of sounds the board itself sends at their own times, to the cycle,
 *   as the arcade's main board sent them: after the ROM, tools/drvbuild.mjs; another sound meanwhile goes on as well)
 * Integer only, Thumb (ARMv6-M). Built by tools/drvbuild.mjs; its image ends with "WSND", 1, the ROM's place in it: an
 * emulator may run its own build of this file (-DNATIVE) on that ROM, as the real chip runs the ARM code natively. */
#include <stdint.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef int32_t s32; typedef int16_t s16;
#ifdef NATIVE                           /* (js7800's own build of this file: the ROM where the uploaded driver has it) */
static const u8 *ROM;
void wsnd_native_rom(const u8 *p) { ROM = p; }
#define entry wsnd_entry
#define ENTRY
#else
#include "wsnd_rom.h"                   /* ROM[4096], then the runs */
#define ENTRY __attribute__((section(".entry")))
#endif

typedef struct {
    const u8 *rom; u32 rom_len; u8 *cpu_ram; u8 *maria_ram;
    const u8 *param; u32 param_len;
    const u8 *volatile window; u32 window_at, window_len;
    const u8 *volatile result;
} api_t;

#define CLOCK 894886u                   /* 3579545 / 4 */
#define NOUT  1024

static u8 ram[128];
static u8 ora, ddra, cra, orb, ddrb, crb, inb, cb1, dacv;
static u8 A, B, CC; static u16 X, SP, PC; static u8 wai;
static u32 frac;                        /* the next sample's end: cycles, 16.16 */
static u32 over;                        /* cycles run past the last sample's end */
static s32 hp_y, hp_x;                  /* the high-pass: its last output, input (the DAC, 8.8) */
static s16 out[NOUT];
static u8 ready;
static u32 recip[64];                   /* 65536 / k */
static s32 hp_c;                        /* the high-pass: 65536 - k */
static u32 per, per_rate;               /* cycles a sample (16.16), at this rate */
static const u8 *rq;                    /* the run playing: its next step (0: none) */
static s32 rq_wait;                     /* cycles till that step */

/* (no division in this core: shift and subtract, at set-up only) */
static u32 udiv(u32 n, u32 d)
{
    u32 q = 0, r = 0;
    for (int i = 31; i >= 0; i--) { r = r << 1 | (n >> i & 1); if (r >= d) { r -= d; q |= 1u << i; } }
    return q;
}

/* the PIA */
static u8 pia_r(u32 o)
{
    switch (o & 3) {
    case 0: return cra & 4 ? ora : ddra;
    case 1: return cra;
    case 2: if (crb & 4) { crb &= 0x3f; return (u8)((inb & ~ddrb) | (orb & ddrb)); } return ddrb;
    default: return crb;
    }
}
static void pia_w(u32 o, u8 v)
{
    switch (o & 3) {
    case 0: if (cra & 4) { ora = v; dacv = v; } else ddra = v; break;
    case 1: cra = (u8)((cra & 0xc0) | (v & 0x3f)); break;
    case 2: if (crb & 4) orb = v; else ddrb = v; break;
    default: crb = (u8)((crb & 0xc0) | (v & 0x3f)); break;
    }
}
static void set_cb1(u8 v) { u8 rising = crb & 2; if (v != cb1 && (rising ? v : !v)) crb |= 0x80; cb1 = v; }
static int pia_irq(void) { return ((crb & 0x80) && (crb & 1)) || ((cra & 0x80) && (cra & 1)); }

/* the bus */
static u8 rd(u32 a)
{
    a &= 0xffff;
    if (a < 0x80) return ram[a];
    if (a >= 0x0400 && a < 0x0500) return pia_r(a);
    if (a >= 0xb000) return ROM[a & 0x0fff];
    return 0xff;
}
static void wr(u32 a, u8 v)
{
    a &= 0xffff;
    if (a < 0x80) ram[a] = v;
    else if (a >= 0x0400 && a < 0x0500) pia_w(a, v);
}
static u16 rd16(u32 a) { return (u16)(rd(a) << 8 | rd(a + 1)); }
static void wr16(u32 a, u16 v) { wr(a, (u8)(v >> 8)); wr(a + 1, (u8)v); }
static void push(u8 v) { wr(SP, v); SP--; }
static u8 pull(void) { SP++; return rd(SP); }
static u8 fetch(void) { return rd(PC++); }
static u16 fetch16(void) { u16 v = rd16(PC); PC += 2; return v; }

/* flags: H $20 I $10 N 8 Z 4 V 2 C 1 */
static void nz(u32 v) { CC = (u8)((CC & ~0x0c) | (v & 0x80 ? 8 : 0) | ((v & 255) == 0 ? 4 : 0)); }
static void nz16(u32 v) { CC = (u8)((CC & ~0x0c) | (v & 0x8000 ? 8 : 0) | ((v & 0xffff) == 0 ? 4 : 0)); }
static void stack_all(void) { push((u8)PC); push((u8)(PC >> 8)); push((u8)X); push((u8)(X >> 8)); push(A); push(B); push(CC); }
static u8 add(u32 a, u32 b, u32 c)
{
    u32 r = a + b + c;
    CC = (u8)((CC & ~0x2f) | ((a ^ b ^ r) & 0x10 ? 0x20 : 0) | (r & 0x80 ? 8 : 0) | ((r & 255) == 0 ? 4 : 0) | (~(a ^ b) & (a ^ r) & 0x80 ? 2 : 0) | (r & 0x100 ? 1 : 0));
    return (u8)r;
}
static u8 sub(u32 a, u32 b, u32 c)
{
    u32 r = a - b - c;
    CC = (u8)((CC & ~0x0f) | (r & 0x80 ? 8 : 0) | ((r & 255) == 0 ? 4 : 0) | ((a ^ b) & (a ^ r) & 0x80 ? 2 : 0) | (r & 0x100 ? 1 : 0));
    return (u8)r;
}
static u8 logic(u32 v) { CC &= (u8)~2; nz(v); return (u8)v; }

/* the read-modify-write ops by the low nibble of $4x-$7x: the result, or -1 (TST: nothing written) */
static s32 rmw(u32 op, u32 v)
{
    u32 c = CC & 1, r, n, cc;
    switch (op) {
    case 0x0: r = (u32)(-(s32)v) & 255; CC = (u8)((CC & ~0x0f) | (r & 0x80 ? 8 : 0) | (r == 0 ? 4 : 0) | (r == 0x80 ? 2 : 0) | (r ? 1 : 0)); return (s32)r;
    case 0x3: r = ~v & 255; CC = (u8)((CC & ~0x0f) | (r & 0x80 ? 8 : 0) | (r == 0 ? 4 : 0) | 1); return (s32)r;
    case 0x4: r = v >> 1; CC = (u8)((CC & ~0x0f) | (r == 0 ? 4 : 0) | (v & 1 ? 3 : 0)); return (s32)r;
    case 0x6: r = (v >> 1) | (c << 7); n = r >> 7; cc = v & 1; CC = (u8)((CC & ~0x0f) | (n ? 8 : 0) | (r == 0 ? 4 : 0) | ((n ^ cc) ? 2 : 0) | cc); return (s32)r;
    case 0x7: r = (v >> 1) | (v & 0x80); n = r >> 7; cc = v & 1; CC = (u8)((CC & ~0x0f) | (n ? 8 : 0) | (r == 0 ? 4 : 0) | ((n ^ cc) ? 2 : 0) | cc); return (s32)r;
    case 0x8: r = (v << 1) & 255; n = r >> 7; cc = v >> 7; CC = (u8)((CC & ~0x0f) | (n ? 8 : 0) | (r == 0 ? 4 : 0) | ((n ^ cc) ? 2 : 0) | cc); return (s32)r;
    case 0x9: r = ((v << 1) | c) & 255; n = r >> 7; cc = v >> 7; CC = (u8)((CC & ~0x0f) | (n ? 8 : 0) | (r == 0 ? 4 : 0) | ((n ^ cc) ? 2 : 0) | cc); return (s32)r;
    case 0xa: r = (v - 1) & 255; CC = (u8)((CC & ~0x0e) | (r & 0x80 ? 8 : 0) | (r == 0 ? 4 : 0) | (v == 0x80 ? 2 : 0)); return (s32)r;
    case 0xc: r = (v + 1) & 255; CC = (u8)((CC & ~0x0e) | (r & 0x80 ? 8 : 0) | (r == 0 ? 4 : 0) | (v == 0x7f ? 2 : 0)); return (s32)r;
    case 0xd: CC = (u8)((CC & ~0x0f) | (v & 0x80 ? 8 : 0) | (v == 0 ? 4 : 0)); return -1;
    case 0xf: CC = (u8)((CC & ~0x0f) | 4); return 0;
    }
    return -1;
}
static int branch(u32 op)
{
    u32 c = CC & 1, v = (CC >> 1) & 1, z = (CC >> 2) & 1, n = (CC >> 3) & 1;
    switch (op) {
    case 0x20: return 1; case 0x22: return !(c | z); case 0x23: return (c | z) != 0; case 0x24: return !c; case 0x25: return c != 0;
    case 0x26: return !z; case 0x27: return z != 0; case 0x28: return !v; case 0x29: return v != 0; case 0x2a: return !n; case 0x2b: return n != 0;
    case 0x2c: return !(n ^ v); case 0x2d: return (n ^ v) != 0; case 0x2e: return !(z | (n ^ v)); case 0x2f: return (z | (n ^ v)) != 0;
    }
    return 0;
}

/* one instruction: its cycles */
static u32 step(void)
{
    if (wai) return 1;
    u32 op = fetch();
    if (op >= 0x20 && op <= 0x2f) { u32 d = fetch(); if (branch(op)) PC = (u16)(PC + (s32)(int8_t)d); return 4; }
    if (op >= 0x40 && op <= 0x5f) {
        s32 r = rmw(op & 15, op < 0x50 ? A : B);
        if (r >= 0) { if (op < 0x50) A = (u8)r; else B = (u8)r; }
        return 2;
    }
    if (op >= 0x60 && op <= 0x7f) {
        u32 ea = op < 0x70 ? (u16)(X + fetch()) : fetch16(), lo = op & 15;
        if (lo == 0xe) { PC = (u16)ea; return op < 0x70 ? 4 : 3; }
        s32 r = rmw(lo, lo == 0xf ? 0 : rd(ea));
        if (r >= 0) wr(ea, (u8)r);
        return op < 0x70 ? 7 : 6;
    }
    if (op >= 0x80) {
        u32 mode = (op >> 4) & 3, isB = op >= 0xc0, lo = op & 15, w16 = lo == 0xc || lo == 0xe || lo == 0xf, ea, cyc;
        if (lo == 0xd && !isB) {        /* BSR / JSR */
            if (mode == 0) { u32 d = fetch(); push((u8)PC); push((u8)(PC >> 8)); PC = (u16)(PC + (s32)(int8_t)d); return 8; }
            if (mode == 1) return 2;    /* (not a 6800 instruction) */
            ea = mode == 2 ? (u16)(X + fetch()) : fetch16();
            push((u8)PC); push((u8)(PC >> 8)); PC = (u16)ea; return mode == 2 ? 8 : 9;
        }
        if (mode == 0) { ea = PC; PC = (u16)(PC + (w16 ? 2 : 1)); cyc = w16 ? 3 : 2; }
        else if (mode == 1) { ea = fetch(); cyc = 3; }
        else if (mode == 2) { ea = (u16)(X + fetch()); cyc = 5; }
        else { ea = fetch16(); cyc = 4; }
        if (w16) {
            if (lo == 0xc) { u32 m = rd16(ea), r = X - m; CC = (u8)((CC & ~0x0e) | (r & 0x8000 ? 8 : 0) | ((r & 0xffff) == 0 ? 4 : 0) | (((X ^ m) & (X ^ r)) & 0x8000 ? 2 : 0)); return cyc + 1; }
            if (lo == 0xe) { u16 v = rd16(ea); if (isB) X = v; else SP = v; CC &= (u8)~2; nz16(v); return cyc + 1; }
            { u16 v = isB ? X : SP; wr16(ea, v); CC &= (u8)~2; nz16(v); return cyc + 2; }
        }
        u8 acc = isB ? B : A, res;
        if (lo == 0x7) { wr(ea, acc); logic(acc); return cyc + 1; }
        u32 m = rd(ea);
        switch (lo) {
        case 0x0: res = sub(acc, m, 0); break;
        case 0x1: sub(acc, m, 0); return cyc;
        case 0x2: res = sub(acc, m, CC & 1); break;
        case 0x4: res = logic(acc & m); break;
        case 0x5: logic(acc & m); return cyc;
        case 0x6: res = logic(m); break;
        case 0x8: res = logic(acc ^ m); break;
        case 0x9: res = add(acc, m, CC & 1); break;
        case 0xa: res = logic(acc | m); break;
        case 0xb: res = add(acc, m, 0); break;
        default: return cyc;
        }
        if (isB) B = res; else A = res;
        return cyc;
    }
    switch (op) {
    case 0x01: return 2;
    case 0x06: CC = A | 0xc0; return 2;
    case 0x07: A = CC | 0xc0; return 2;
    case 0x08: X++; CC = (u8)((CC & ~4) | (X == 0 ? 4 : 0)); return 4;
    case 0x09: X--; CC = (u8)((CC & ~4) | (X == 0 ? 4 : 0)); return 4;
    case 0x0a: CC &= (u8)~2; return 2; case 0x0b: CC |= 2; return 2;
    case 0x0c: CC &= (u8)~1; return 2; case 0x0d: CC |= 1; return 2;
    case 0x0e: CC &= (u8)~0x10; return 2; case 0x0f: CC |= 0x10; return 2;
    case 0x10: A = sub(A, B, 0); return 2;
    case 0x11: sub(A, B, 0); return 2;
    case 0x16: B = logic(A); return 2;
    case 0x17: A = logic(B); return 2;
    case 0x19: {                        /* DAA */
        u32 a = A, c = CC & 1, adj = 0, lo = a & 15, hi = a >> 4, h = CC & 0x20;
        if (h || lo > 9) adj |= 0x06;
        if (c || hi > 9 || (hi > 8 && lo > 9)) { adj |= 0x60; c = 1; }
        a = (a + adj) & 255; A = (u8)a; CC = (u8)((CC & ~0x0f) | (a & 0x80 ? 8 : 0) | (a == 0 ? 4 : 0) | c); return 2;
    }
    case 0x1b: A = add(A, B, 0); return 2;
    case 0x30: X = (u16)(SP + 1); return 4;
    case 0x31: SP++; return 4;
    case 0x32: A = pull(); return 4;
    case 0x33: B = pull(); return 4;
    case 0x34: SP--; return 4;
    case 0x35: SP = (u16)(X - 1); return 4;
    case 0x36: push(A); return 4;
    case 0x37: push(B); return 4;
    case 0x39: { u16 h = pull(); PC = (u16)(h << 8 | pull()); return 5; }
    case 0x3b: { CC = pull() | 0xc0; B = pull(); A = pull(); u16 xh = pull(); X = (u16)(xh << 8 | pull()); u16 ph = pull(); PC = (u16)(ph << 8 | pull()); return 10; }
    case 0x3e: stack_all(); wai = 1; return 9;
    case 0x3f: stack_all(); CC |= 0x10; PC = rd16(0xfffa); return 12;
    }
    return 2;                           /* (not a 6800 instruction: skipped) */
}
static u32 irq(void)
{
    if (CC & 0x10) return 0;
    if (!wai) stack_all();
    wai = 0; CC |= 0x10; PC = rd16(0xfff8); return 12;
}
/* run at least n cycles (an instruction is not split): the cycles run; the DAC's value times its cycles added to *sum */
static u32 run(u32 n, u32 *sum)
{
    u32 c = 0;
    while (c < n) {
        if (wai && !pia_irq()) {        /* (waiting for an interrupt that won't come in this slice: the rest at once) */
            if (sum) *sum += dacv * (n - c);
            return n;
        }
        u32 k = pia_irq() ? irq() : 0;
        k += step();
        if (sum) *sum += dacv * k;
        c += k;
    }
    return c;
}

static void reset(void)
{
    for (u32 i = 0; i < 128; i++) ram[i] = 0;
    ora = ddra = cra = orb = ddrb = crb = cb1 = 0; inb = 0xff; dacv = 0x80;
    A = B = 0; X = SP = 0; CC = 0xd0; wai = 0; PC = rd16(0xfffe);
    run(CLOCK / 4, 0);                  /* (the board settles: a quarter second) */
    frac = over = 0; hp_y = 0; hp_x = (s32)dacv << 8;
    for (u32 i = 1; i < 64; i++) recip[i] = udiv(65536, i);
    per_rate = 0; rq = 0;
}
static void command(u8 lines) { inb = lines | 0xc0; set_cb1((lines & 0x3f) != 0x3f); }
static void sound(u8 n) { command(0x3f); run(100, 0); command((u8)(~n & 0x3f)); }
static void run_start(u32 id)
{
    const u8 *r = ROM + 4096;
    if (id >= r[0]) return;
    rq = r + (r[1 + 2 * id] | r[2 + 2 * id] << 8); rq_wait = (s32)(rq[0] | rq[1] << 8) << 4;
}
/* the run's steps due in the next c cycles: their sounds (at the start of the sample they fall in) */
static void run_steps(u32 c)
{
    while (rq && rq_wait <= (s32)c) {
        if (rq[2] == 0xff) { rq = 0; return; }
        sound(rq[2]); rq += 3;
        rq_wait += (s32)(rq[0] | rq[1] << 8) << 4;
    }
    if (rq) rq_wait -= (s32)c;
}

void ENTRY entry(api_t *api, int cmd)
{
    if (!ready || cmd == 3) { ready = 1; reset(); if (cmd == 3) return; }
    const u8 *q = api->param;
    if (cmd == 1) { if (api->param_len < 1) return; if (q[0] & 0x80) run_start(q[0] & 0x7f); else sound(q[0]); return; }
    if (cmd != 2 || api->param_len < 4) return;
    u32 n = q[0] | q[1] << 8, rate = q[2] | q[3] << 8;
    if (n > NOUT) n = NOUT;
    if (!rate) return;
    /* each sample: the board's cycles in it (16.16 from the clock), the DAC averaged over them; then the 20 Hz high-pass
     * (y = k (y + x - x'), k = 1 - c, c = 2 pi 20 / rate) */
    if (rate != per_rate) { per_rate = rate; per = udiv(CLOCK << 8, rate) << 8; hp_c = (s32)udiv(8235425u, rate); }
    for (u32 i = 0; i < n; i++) {
        frac += per;
        u32 cyc = frac >> 16, sum = 0, ran = 0;
        frac &= 0xffff;
        if (rq) run_steps(cyc);
        if (cyc > over) { ran = run(cyc - over, &sum); over = over + ran - cyc; } else over -= cyc;
        s32 x = ran && ran < 64 ? (s32)((sum * recip[ran]) >> 8) : (s32)dacv << 8;     /* the DAC, 8.8 */
        s32 t = hp_y + x - hp_x;
        hp_y = t - ((t * hp_c) >> 16); hp_x = x;
        s32 v = hp_y >> 1;                                              /* (128 of the DAC: 16384) */
        out[i] = (s16)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    api->result = (const u8 *)out;
}
