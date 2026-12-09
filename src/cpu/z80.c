/* Z80 interpreter for the billboard board (src/board/billboard.c). Decoding follows the standard x/y/z/p/q split of
 * the opcode byte (Zilog Z80 CPU User Manual UM0080 instruction set; undocumented behaviour as commonly documented:
 * "The Undocumented Z80 Documented", Sean Young). */
#include <string.h>
#include "z80.h"

enum { FC = 0x01, FN = 0x02, FP = 0x04, FX = 0x08, FH = 0x10, FY = 0x20, FZ = 0x40, FS = 0x80 };

static uint8_t SZ53[256], SZ53P[256];
static int tables_done;
static void tables(void)
{
    for (int i = 0; i < 256; i++) {
        int p = 0;
        for (int b = 0; b < 8; b++) p ^= (i >> b) & 1;
        SZ53[i] = (uint8_t)((i & (FS | FY | FX)) | (i ? 0 : FZ));
        SZ53P[i] = (uint8_t)(SZ53[i] | (p ? 0 : FP));
    }
    tables_done = 1;
}

#define RD(a) z->rd(z->ctx, (uint16_t)(a))
#define WR(a, v) z->wr(z->ctx, (uint16_t)(a), (uint8_t)(v))
static uint8_t fetch(Z80 *z) { return RD(z->pc++); }
static uint16_t fetch16(Z80 *z) { uint8_t lo = fetch(z); return (uint16_t)(lo | fetch(z) << 8); }
static uint16_t rd16(Z80 *z, uint16_t a) { return (uint16_t)(RD(a) | RD(a + 1) << 8); }
static void wr16(Z80 *z, uint16_t a, uint16_t v) { WR(a, v & 0xff); WR(a + 1, v >> 8); }
static void push(Z80 *z, uint16_t v) { z->sp -= 2; wr16(z, z->sp, v); }
static uint16_t pop(Z80 *z) { uint16_t v = rd16(z, z->sp); z->sp += 2; return v; }
static uint16_t BC(Z80 *z) { return (uint16_t)(z->b << 8 | z->c); }
static uint16_t DE(Z80 *z) { return (uint16_t)(z->d << 8 | z->e); }
static uint16_t HL(Z80 *z) { return (uint16_t)(z->h << 8 | z->l); }
static void setBC(Z80 *z, uint16_t v) { z->b = (uint8_t)(v >> 8); z->c = (uint8_t)v; }
static void setDE(Z80 *z, uint16_t v) { z->d = (uint8_t)(v >> 8); z->e = (uint8_t)v; }
static void setHL(Z80 *z, uint16_t v) { z->h = (uint8_t)(v >> 8); z->l = (uint8_t)v; }
static void inc_r(Z80 *z) { z->r = (uint8_t)((z->r & 0x80) | ((z->r + 1) & 0x7f)); }

/* index mode of the current instruction: 0 HL, 1 IX, 2 IY */
static uint16_t idx_get(Z80 *z, int m) { return m == 0 ? HL(z) : m == 1 ? z->ix : z->iy; }
static void idx_set(Z80 *z, int m, uint16_t v) { if (m == 0) setHL(z, v); else if (m == 1) z->ix = v; else z->iy = v; }

/* 8-bit register r[k] (k != 6); with an index prefix H/L mean the index register's halves */
static uint8_t reg8(Z80 *z, int k, int m)
{
    switch (k) {
    case 0: return z->b; case 1: return z->c; case 2: return z->d; case 3: return z->e;
    case 4: return m == 0 ? z->h : m == 1 ? (uint8_t)(z->ix >> 8) : (uint8_t)(z->iy >> 8);
    case 5: return m == 0 ? z->l : m == 1 ? (uint8_t)z->ix : (uint8_t)z->iy;
    default: return z->a;
    }
}
static void set8(Z80 *z, int k, int m, uint8_t v)
{
    switch (k) {
    case 0: z->b = v; break; case 1: z->c = v; break; case 2: z->d = v; break; case 3: z->e = v; break;
    case 4: if (m == 0) z->h = v; else if (m == 1) z->ix = (uint16_t)((z->ix & 0xff) | v << 8); else z->iy = (uint16_t)((z->iy & 0xff) | v << 8); break;
    case 5: if (m == 0) z->l = v; else if (m == 1) z->ix = (uint16_t)((z->ix & 0xff00) | v); else z->iy = (uint16_t)((z->iy & 0xff00) | v); break;
    default: z->a = v; break;
    }
}

/* ---- ALU ---- */
static void add8(Z80 *z, uint8_t v, int carry)
{
    int c = carry && (z->f & FC), r = z->a + v + c;
    z->f = (uint8_t)(SZ53[r & 0xff] | ((z->a ^ v ^ r) & FH) | (((z->a ^ ~v) & (z->a ^ r) & 0x80) ? FP : 0) | (r > 0xff ? FC : 0));
    z->a = (uint8_t)r;
}
static uint8_t sub8f(Z80 *z, uint8_t v, int carry)   /* returns result, sets flags */
{
    int c = carry && (z->f & FC), r = z->a - v - c;
    z->f = (uint8_t)(SZ53[r & 0xff] | ((z->a ^ v ^ r) & FH) | (((z->a ^ v) & (z->a ^ r) & 0x80) ? FP : 0) | ((r & 0x100) ? FC : 0) | FN);
    return (uint8_t)r;
}
static void alu(Z80 *z, int op, uint8_t v)
{
    switch (op) {
    case 0: add8(z, v, 0); break;
    case 1: add8(z, v, 1); break;
    case 2: z->a = sub8f(z, v, 0); break;
    case 3: z->a = sub8f(z, v, 1); break;
    case 4: z->a &= v; z->f = (uint8_t)(SZ53P[z->a] | FH); break;
    case 5: z->a ^= v; z->f = SZ53P[z->a]; break;
    case 6: z->a |= v; z->f = SZ53P[z->a]; break;
    default: sub8f(z, v, 0); z->f = (uint8_t)((z->f & ~(FY | FX)) | (v & (FY | FX))); break;   /* CP: Y/X from the operand */
    }
}
static uint8_t inc8(Z80 *z, uint8_t v)
{
    uint8_t r = (uint8_t)(v + 1);
    z->f = (uint8_t)((z->f & FC) | SZ53[r] | ((r & 0x0f) == 0 ? FH : 0) | (r == 0x80 ? FP : 0));
    return r;
}
static uint8_t dec8(Z80 *z, uint8_t v)
{
    uint8_t r = (uint8_t)(v - 1);
    z->f = (uint8_t)((z->f & FC) | SZ53[r] | ((r & 0x0f) == 0x0f ? FH : 0) | (r == 0x7f ? FP : 0) | FN);
    return r;
}
static uint16_t add16(Z80 *z, uint16_t a, uint16_t b)
{
    uint32_t r = (uint32_t)a + b;
    z->f = (uint8_t)((z->f & (FS | FZ | FP)) | (((a ^ b ^ r) >> 8) & FH) | ((r >> 8) & (FY | FX)) | (r > 0xffff ? FC : 0));
    return (uint16_t)r;
}
static uint16_t adc16(Z80 *z, uint16_t a, uint16_t b)
{
    uint32_t r = (uint32_t)a + b + (z->f & FC);
    z->f = (uint8_t)((((a ^ b ^ r) >> 8) & FH) | ((r >> 8) & (FS | FY | FX)) | ((r & 0xffff) ? 0 : FZ) |
                     (((a ^ ~b) & (a ^ r) & 0x8000) ? FP : 0) | (r > 0xffff ? FC : 0));
    return (uint16_t)r;
}
static uint16_t sbc16(Z80 *z, uint16_t a, uint16_t b)
{
    uint32_t r = (uint32_t)a - b - (z->f & FC);
    z->f = (uint8_t)((((a ^ b ^ r) >> 8) & FH) | ((r >> 8) & (FS | FY | FX)) | ((r & 0xffff) ? 0 : FZ) |
                     (((a ^ b) & (a ^ r) & 0x8000) ? FP : 0) | ((r & 0x10000) ? FC : 0) | FN);
    return (uint16_t)r;
}
static uint8_t rot(Z80 *z, int op, uint8_t v)
{
    int c = 0, r = v;
    switch (op) {
    case 0: c = v >> 7; r = (v << 1) | c; break;                     /* RLC */
    case 1: c = v & 1; r = (v >> 1) | (c << 7); break;               /* RRC */
    case 2: c = v >> 7; r = (v << 1) | (z->f & FC); break;           /* RL */
    case 3: c = v & 1; r = (v >> 1) | ((z->f & FC) << 7); break;     /* RR */
    case 4: c = v >> 7; r = v << 1; break;                           /* SLA */
    case 5: c = v & 1; r = (v >> 1) | (v & 0x80); break;             /* SRA */
    case 6: c = v >> 7; r = (v << 1) | 1; break;                     /* SLL (undocumented) */
    default: c = v & 1; r = v >> 1; break;                           /* SRL */
    }
    r &= 0xff;
    z->f = (uint8_t)(SZ53P[r] | (c ? FC : 0));
    return (uint8_t)r;
}
static int cond(Z80 *z, int y)
{
    switch (y) {
    case 0: return !(z->f & FZ); case 1: return (z->f & FZ) != 0;
    case 2: return !(z->f & FC); case 3: return (z->f & FC) != 0;
    case 4: return !(z->f & FP); case 5: return (z->f & FP) != 0;
    case 6: return !(z->f & FS); default: return (z->f & FS) != 0;
    }
}
static uint16_t rp(Z80 *z, int p, int m) { return p == 0 ? BC(z) : p == 1 ? DE(z) : p == 2 ? idx_get(z, m) : z->sp; }
static void set_rp(Z80 *z, int p, int m, uint16_t v) { if (p == 0) setBC(z, v); else if (p == 1) setDE(z, v); else if (p == 2) idx_set(z, m, v); else z->sp = v; }
static uint16_t rp2(Z80 *z, int p, int m) { return p == 3 ? (uint16_t)(z->a << 8 | z->f) : rp(z, p, m); }
static void set_rp2(Z80 *z, int p, int m, uint16_t v) { if (p == 3) { z->a = (uint8_t)(v >> 8); z->f = (uint8_t)v; } else set_rp(z, p, m, v); }

static void daa(Z80 *z)
{
    uint8_t a = z->a, corr = 0, c = z->f & FC;
    if ((z->f & FH) || (a & 0x0f) > 9) corr |= 0x06;
    if (c || a > 0x99) { corr |= 0x60; c = FC; }
    uint8_t r = (z->f & FN) ? (uint8_t)(a - corr) : (uint8_t)(a + corr);
    uint8_t h = (z->f & FN) ? (((z->f & FH) && (a & 0x0f) < 6) ? FH : 0) : (((a & 0x0f) > 9) ? FH : 0);
    z->a = r;
    z->f = (uint8_t)(SZ53P[r] | h | (z->f & FN) | c);
}

/* ---- CB / DDCB / FDCB ---- */
static int exec_cb(Z80 *z, int m, uint16_t ea)
{
    uint8_t op = m ? fetch(z) : fetch(z);   /* with an index prefix the displacement was read before the opcode */
    if (!m) inc_r(z);
    int x = op >> 6, y = (op >> 3) & 7, k = op & 7;
    uint8_t v;
    int mem = m || k == 6;
    if (m) v = RD(ea);
    else v = k == 6 ? RD(HL(z)) : reg8(z, k, 0);
    if (x == 1) {   /* BIT */
        uint8_t r = v & (1 << y);
        z->f = (uint8_t)((z->f & FC) | FH | (r ? 0 : (FZ | FP)) | (r & FS));
        z->f = (uint8_t)((z->f & ~(FY | FX)) | ((mem ? (uint8_t)(ea >> 8) : v) & (FY | FX)));
        return m ? 16 : k == 6 ? 12 : 8;
    }
    uint8_t r = x == 0 ? rot(z, y, v) : x == 2 ? (uint8_t)(v & ~(1 << y)) : (uint8_t)(v | (1 << y));
    if (m) { WR(ea, r); if (k != 6) set8(z, k, 0, r); return 19; }
    if (k == 6) { WR(HL(z), r); return 15; }
    set8(z, k, 0, r);
    return 8;
}

/* ---- ED ---- */
static int exec_ed(Z80 *z)
{
    uint8_t op = fetch(z);
    inc_r(z);
    int x = op >> 6, y = (op >> 3) & 7, k = op & 7, p = y >> 1, q = y & 1;
    if (x == 1) {
        switch (k) {
        case 0: { uint8_t v = z->in(z->ctx, BC(z)); if (y != 6) set8(z, y, 0, v); z->f = (uint8_t)((z->f & FC) | SZ53P[v]); return 12; }
        case 1: z->out(z->ctx, BC(z), y == 6 ? 0 : reg8(z, y, 0)); return 12;
        case 2: setHL(z, q ? adc16(z, HL(z), rp(z, p, 0)) : sbc16(z, HL(z), rp(z, p, 0))); return 15;
        case 3: { uint16_t a = fetch16(z); if (q) set_rp(z, p, 0, rd16(z, a)); else wr16(z, a, rp(z, p, 0)); return 20; }
        case 4: { uint8_t v = z->a; z->a = 0; z->a = sub8f(z, v, 0); return 8; }   /* NEG */
        case 5: z->pc = pop(z); z->iff1 = z->iff2; return 14;                       /* RETN / RETI */
        case 6: z->im = (uint8_t)((y & 3) == 0 || (y & 3) == 1 ? 0 : (y & 3) - 1); return 8;
        default:
            switch (y) {
            case 0: z->i = z->a; return 9;
            case 1: z->r = z->a; return 9;
            case 2: z->a = z->i; z->f = (uint8_t)((z->f & FC) | SZ53[z->a] | (z->iff2 ? FP : 0)); return 9;
            case 3: z->a = z->r; z->f = (uint8_t)((z->f & FC) | SZ53[z->a] | (z->iff2 ? FP : 0)); return 9;
            case 4: { uint8_t v = RD(HL(z)); WR(HL(z), (z->a << 4) | (v >> 4)); z->a = (uint8_t)((z->a & 0xf0) | (v & 0x0f)); z->f = (uint8_t)((z->f & FC) | SZ53P[z->a]); return 18; }   /* RRD */
            case 5: { uint8_t v = RD(HL(z)); WR(HL(z), (v << 4) | (z->a & 0x0f)); z->a = (uint8_t)((z->a & 0xf0) | (v >> 4)); z->f = (uint8_t)((z->f & FC) | SZ53P[z->a]); return 18; }   /* RLD */
            default: return 8;
            }
        }
    }
    if (x == 2 && k <= 3 && y >= 4) {   /* block instructions */
        int dir = (y & 1) ? -1 : 1, rep = y >= 6;
        switch (k) {
        case 0: {   /* LDI / LDD / LDIR / LDDR */
            uint8_t v = RD(HL(z));
            WR(DE(z), v);
            setHL(z, (uint16_t)(HL(z) + dir)); setDE(z, (uint16_t)(DE(z) + dir)); setBC(z, (uint16_t)(BC(z) - 1));
            uint8_t n = (uint8_t)(v + z->a);
            z->f = (uint8_t)((z->f & (FS | FZ | FC)) | (BC(z) ? FP : 0) | (n & FX) | ((n << 4) & FY));
            if (rep && BC(z)) { z->pc -= 2; return 21; }
            return 16;
        }
        case 1: {   /* CPI / CPD / CPIR / CPDR */
            uint8_t v = RD(HL(z)), r = (uint8_t)(z->a - v);
            int h = (z->a ^ v ^ r) & FH;
            setHL(z, (uint16_t)(HL(z) + dir)); setBC(z, (uint16_t)(BC(z) - 1));
            uint8_t n = (uint8_t)(r - (h ? 1 : 0));
            z->f = (uint8_t)((z->f & FC) | (SZ53[r] & ~(FY | FX)) | h | (BC(z) ? FP : 0) | FN | (n & FX) | ((n << 4) & FY));
            if (rep && BC(z) && r) { z->pc -= 2; return 21; }
            return 16;
        }
        case 2: {   /* INI / IND / INIR / INDR */
            uint8_t v = z->in(z->ctx, BC(z));
            WR(HL(z), v);
            z->b--; setHL(z, (uint16_t)(HL(z) + dir));
            z->f = (uint8_t)(SZ53[z->b] | FN | (z->f & FC));   /* manual: C not affected */
            if (rep && z->b) { z->pc -= 2; return 21; }
            return 16;
        }
        default: {  /* OUTI / OUTD / OTIR / OTDR */
            uint8_t v = RD(HL(z));
            z->b--;
            z->out(z->ctx, BC(z), v);
            setHL(z, (uint16_t)(HL(z) + dir));
            z->f = (uint8_t)(SZ53[z->b] | FN | (z->f & FC));
            if (rep && z->b) { z->pc -= 2; return 21; }
            return 16;
        }
        }
    }
    return 8;   /* other ED opcodes: no operation */
}

/* ---- main table (m: 0 none, 1 DD, 2 FD) ---- */
static int exec_main(Z80 *z, uint8_t op, int m)
{
    int x = op >> 6, y = (op >> 3) & 7, k = op & 7, p = y >> 1, q = y & 1;
    int extra = 0;   /* the prefix byte's 4 cycles are added by the DD/FD dispatch */
    /* (HL) operand: with an index prefix it is (IX+d) / (IY+d), the displacement following the opcode */
    #define EA() (m ? (uint16_t)(idx_get(z, m) + (int8_t)fetch(z)) : HL(z))
    switch (x) {
    case 0:
        switch (k) {
        case 0:
            switch (y) {
            case 0: return 4;
            case 1: { uint8_t t = z->a; z->a = z->a2; z->a2 = t; t = z->f; z->f = z->f2; z->f2 = t; return 4; }
            case 2: { int8_t d = (int8_t)fetch(z); if (--z->b) { z->pc = (uint16_t)(z->pc + d); return 13; } return 8; }
            case 3: { int8_t d = (int8_t)fetch(z); z->pc = (uint16_t)(z->pc + d); return 12; }
            default: { int8_t d = (int8_t)fetch(z); if (cond(z, y - 4)) { z->pc = (uint16_t)(z->pc + d); return 12; } return 7; }
            }
        case 1:
            if (!q) { set_rp(z, p, m, fetch16(z)); return 10 + extra; }
            idx_set(z, m, add16(z, idx_get(z, m), rp(z, p, m))); return 11 + extra;
        case 2:
            switch (y) {
            case 0: WR(BC(z), z->a); return 7;
            case 1: z->a = RD(BC(z)); return 7;
            case 2: WR(DE(z), z->a); return 7;
            case 3: z->a = RD(DE(z)); return 7;
            case 4: wr16(z, fetch16(z), idx_get(z, m)); return 16 + extra;
            case 5: idx_set(z, m, rd16(z, fetch16(z))); return 16 + extra;
            case 6: WR(fetch16(z), z->a); return 13;
            default: z->a = RD(fetch16(z)); return 13;
            }
        case 3:
            set_rp(z, p, m, (uint16_t)(rp(z, p, m) + (q ? -1 : 1))); return 6 + extra;
        case 4: case 5:
            if (y == 6) { uint16_t a = EA(); uint8_t v = RD(a); WR(a, k == 4 ? inc8(z, v) : dec8(z, v)); return m ? 19 : 11; }
            set8(z, y, m, k == 4 ? inc8(z, reg8(z, y, m)) : dec8(z, reg8(z, y, m))); return 4 + extra;
        case 6:
            if (y == 6) { uint16_t a = EA(); WR(a, fetch(z)); return m ? 15 : 10; }
            set8(z, y, m, fetch(z)); return 7 + extra;
        default:
            switch (y) {
            case 0: z->a = (uint8_t)(z->a << 1 | z->a >> 7); z->f = (uint8_t)((z->f & (FS | FZ | FP)) | (z->a & (FY | FX | FC))); return 4;
            case 1: z->f = (uint8_t)((z->f & (FS | FZ | FP)) | (z->a & FC)); z->a = (uint8_t)(z->a >> 1 | z->a << 7); z->f |= z->a & (FY | FX); return 4;
            case 2: { int c = z->a >> 7; z->a = (uint8_t)(z->a << 1 | (z->f & FC)); z->f = (uint8_t)((z->f & (FS | FZ | FP)) | (z->a & (FY | FX)) | c); return 4; }
            case 3: { int c = z->a & 1; z->a = (uint8_t)(z->a >> 1 | (z->f & FC) << 7); z->f = (uint8_t)((z->f & (FS | FZ | FP)) | (z->a & (FY | FX)) | c); return 4; }
            case 4: daa(z); return 4;
            case 5: z->a = (uint8_t)~z->a; z->f = (uint8_t)((z->f & (FS | FZ | FP | FC)) | FH | FN | (z->a & (FY | FX))); return 4;
            case 6: z->f = (uint8_t)((z->f & (FS | FZ | FP)) | FC | (z->a & (FY | FX))); return 4;
            default: z->f = (uint8_t)(((z->f & (FS | FZ | FP | FC)) | ((z->f & FC) ? FH : 0) | (z->a & (FY | FX))) ^ FC); return 4;
            }
        }
    case 1:
        if (y == 6 && k == 6) { z->halted = 1; z->pc--; return 4; }
        if (k == 6) { uint16_t a = EA(); set8(z, y, 0, RD(a)); return m ? 15 : 7; }     /* LD r,(HL): H/L stay H/L */
        if (y == 6) { uint16_t a = EA(); WR(a, reg8(z, k, 0)); return m ? 15 : 7; }
        set8(z, y, m, reg8(z, k, m)); return 4 + extra;
    case 2:
        if (k == 6) { uint16_t a = EA(); alu(z, y, RD(a)); return m ? 15 : 7; }
        alu(z, y, reg8(z, k, m)); return 4 + extra;
    default:
        switch (k) {
        case 0: if (cond(z, y)) { z->pc = pop(z); return 11; } return 5;
        case 1:
            if (!q) { set_rp2(z, p, m, pop(z)); return 10 + extra; }
            switch (p) {
            case 0: z->pc = pop(z); return 10;
            case 1: { uint8_t t;
                t = z->b; z->b = z->b2; z->b2 = t; t = z->c; z->c = z->c2; z->c2 = t;
                t = z->d; z->d = z->d2; z->d2 = t; t = z->e; z->e = z->e2; z->e2 = t;
                t = z->h; z->h = z->h2; z->h2 = t; t = z->l; z->l = z->l2; z->l2 = t; return 4; }
            case 2: z->pc = idx_get(z, m); return 4 + extra;
            default: z->sp = idx_get(z, m); return 6 + extra;
            }
        case 2: { uint16_t a = fetch16(z); if (cond(z, y)) z->pc = a; return 10; }
        case 3:
            switch (y) {
            case 0: z->pc = fetch16(z); return 10;
            case 1:
                if (m) { uint16_t ea = (uint16_t)(idx_get(z, m) + (int8_t)fetch(z)); return exec_cb(z, m, ea); }
                return exec_cb(z, 0, 0);
            case 2: { uint8_t n = fetch(z); z->out(z->ctx, (uint16_t)(z->a << 8 | n), z->a); return 11; }
            case 3: { uint8_t n = fetch(z); z->a = z->in(z->ctx, (uint16_t)(z->a << 8 | n)); return 11; }
            case 4: { uint16_t v = rd16(z, z->sp); wr16(z, z->sp, idx_get(z, m)); idx_set(z, m, v); return 19 + extra; }
            case 5: { uint16_t t = DE(z); setDE(z, HL(z)); setHL(z, t); return 4; }
            case 6: z->iff1 = z->iff2 = 0; return 4;
            default: z->iff1 = z->iff2 = 1; z->ei_delay = 1; return 4;
            }
        case 4: { uint16_t a = fetch16(z); if (cond(z, y)) { push(z, z->pc); z->pc = a; return 17; } return 10; }
        case 5:
            if (!q) { push(z, rp2(z, p, m)); return 11 + extra; }
            switch (p) {
            case 0: { uint16_t a = fetch16(z); push(z, z->pc); z->pc = a; return 17; }
            case 1: inc_r(z); return 4 + exec_main(z, fetch(z), 1);
            case 2: return exec_ed(z);
            default: inc_r(z); return 4 + exec_main(z, fetch(z), 2);
            }
        case 6: alu(z, y, fetch(z)); return 7;
        default: push(z, z->pc); z->pc = (uint16_t)(y * 8); return 11;
        }
    }
    #undef EA
}

void z80_reset(Z80 *z)
{
    if (!tables_done) tables();
    z->pc = 0; z->i = z->r = 0; z->iff1 = z->iff2 = 0; z->im = 0; z->halted = 0; z->ei_delay = 0; z->irq = 0;
    z->a = z->f = 0xff; z->sp = 0xffff;
}

int z80_step(Z80 *z)
{
    if (z->irq && z->iff1 && !z->ei_delay) {   /* IM 1 (and IM 0 with RST 38h on the bus): RST 38h */
        if (z->halted) { z->halted = 0; z->pc++; }
        z->iff1 = z->iff2 = 0;
        z->irq = 0;                             /* HOLD_LINE: released on acknowledge */
        inc_r(z);
        push(z, z->pc);
        z->pc = 0x38;
        z->cycles += 13;
        return 13;
    }
    z->ei_delay = 0;
    uint8_t op = fetch(z);
    inc_r(z);
    int c = exec_main(z, op, 0);
    z->cycles += c;
    return c;
}
