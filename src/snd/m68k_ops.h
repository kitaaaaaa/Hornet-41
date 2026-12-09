/* Condition-code arithmetic for the generated 68000 code (standard 68000 semantics). */
#ifndef M68K_OPS_H
#define M68K_OPS_H
#include "m68k.h"

#define MSB(sz) ((sz) == 1 ? 0x80u : (sz) == 2 ? 0x8000u : 0x80000000u)
#define MASK(sz) ((sz) == 1 ? 0xffu : (sz) == 2 ? 0xffffu : 0xffffffffu)

static inline uint32_t sx(uint32_t v, int sz) { return sz == 1 ? (uint32_t)(int32_t)(int8_t)v : sz == 2 ? (uint32_t)(int32_t)(int16_t)v : v; }

static inline void nz(M68K *c, uint32_t r, int sz)
{
    r &= MASK(sz);
    c->sr = (c->sr & ~(uint32_t)(SR_N | SR_Z | SR_V | SR_C)) | (r & MSB(sz) ? SR_N : 0) | (r ? 0 : SR_Z);
}
/* logical ops: N Z set, V C cleared, X unchanged */
static inline uint32_t logic(M68K *c, uint32_t r, int sz) { nz(c, r, sz); return r & MASK(sz); }

static inline uint32_t add_f(M68K *c, uint32_t s, uint32_t d, int sz, int x)
{
    uint32_t m = MASK(sz), h = MSB(sz);
    s &= m; d &= m;
    uint32_t r = (s + d + (uint32_t)x) & m;
    uint32_t cy = ((s & d) | (~r & (s | d))) & h, v = (s ^ r) & (d ^ r) & h;
    c->sr = (c->sr & ~(uint32_t)(SR_X | SR_N | SR_Z | SR_V | SR_C)) |
            (cy ? SR_C | SR_X : 0) | (v ? SR_V : 0) | (r & h ? SR_N : 0) | (r ? 0 : SR_Z);
    return r;
}
static inline uint32_t sub_f(M68K *c, uint32_t s, uint32_t d, int sz, int x, int setx)
{
    uint32_t m = MASK(sz), h = MSB(sz);
    s &= m; d &= m;
    uint32_t r = (d - s - (uint32_t)x) & m;
    uint32_t cy = ((s & ~d) | (r & ~d) | (s & r)) & h, v = (s ^ d) & (r ^ d) & h;
    uint32_t keep = setx ? ~(uint32_t)(SR_X | SR_N | SR_Z | SR_V | SR_C) : ~(uint32_t)(SR_N | SR_Z | SR_V | SR_C);
    c->sr = (c->sr & keep) | (cy ? (setx ? SR_C | SR_X : SR_C) : 0) | (v ? SR_V : 0) | (r & h ? SR_N : 0) | (r ? 0 : SR_Z);
    return r;
}
static inline uint32_t add(M68K *c, uint32_t s, uint32_t d, int sz) { return add_f(c, s, d, sz, 0); }
static inline uint32_t sub(M68K *c, uint32_t s, uint32_t d, int sz) { return sub_f(c, s, d, sz, 0, 1); }
static inline void cmp(M68K *c, uint32_t s, uint32_t d, int sz) { sub_f(c, s, d, sz, 0, 0); }
/* addx/subx/negx: Z is only cleared, never set */
static inline uint32_t addx(M68K *c, uint32_t s, uint32_t d, int sz)
{
    uint32_t z = c->sr & SR_Z, r = add_f(c, s, d, sz, (c->sr & SR_X) ? 1 : 0);
    if (r == 0) c->sr = (c->sr & ~(uint32_t)SR_Z) | z;
    return r;
}
static inline uint32_t subx(M68K *c, uint32_t s, uint32_t d, int sz)
{
    uint32_t z = c->sr & SR_Z, r = sub_f(c, s, d, sz, (c->sr & SR_X) ? 1 : 0, 1);
    if (r == 0) c->sr = (c->sr & ~(uint32_t)SR_Z) | z;
    return r;
}

static inline int cond(M68K *c, int cc)
{
    uint32_t s = c->sr;
    int C = (s & SR_C) != 0, V = (s & SR_V) != 0, Z = (s & SR_Z) != 0, N = (s & SR_N) != 0;
    switch (cc) {
    case 0: return 1;               case 1: return 0;
    case 2: return !C && !Z;        case 3: return C || Z;
    case 4: return !C;              case 5: return C;
    case 6: return !Z;              case 7: return Z;
    case 8: return !V;              case 9: return V;
    case 10: return !N;             case 11: return N;
    case 12: return N == V;         case 13: return N != V;
    case 14: return !Z && N == V;   default: return Z || N != V;
    }
}

/* shifts and rotates; cnt already reduced (register counts mod 64, immediate 1-8) */
static inline uint32_t shift(M68K *c, int type, int left, uint32_t v, uint32_t cnt, int sz)
{
    uint32_t m = MASK(sz), h = MSB(sz), bits = (uint32_t)sz * 8;
    v &= m;
    uint32_t x = (c->sr & SR_X) ? 1 : 0, cy = 0, ov = 0;
    uint32_t keepx = (type == 3) || cnt == 0;   /* ROL/ROR never touch X; a zero count leaves X */
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t old = v;
        if (left) {
            uint32_t out = (v & h) ? 1 : 0;
            switch (type) {
            case 0: case 1: v = (v << 1) & m; break;
            case 2: v = ((v << 1) | x) & m; x = out; break;
            default: v = ((v << 1) | out) & m; break;
            }
            cy = out;
            if (type == 0 && ((old ^ v) & h)) ov = 1;
        } else {
            uint32_t out = v & 1;
            switch (type) {
            case 0: v = (v >> 1) | (v & h); break;
            case 1: v = v >> 1; break;
            case 2: v = (v >> 1) | (x ? h : 0); x = out; break;
            default: v = (v >> 1) | (out ? h : 0); break;
            }
            cy = out;
        }
        if (type < 2) x = cy;
    }
    (void)bits;
    uint32_t sr = c->sr & ~(uint32_t)(SR_N | SR_Z | SR_V | SR_C);
    if (cnt == 0) cy = (type == 2) ? ((c->sr & SR_X) ? 1 : 0) : 0;   /* ROXd #0: C = X */
    if (!keepx) sr = (sr & ~(uint32_t)SR_X) | (x ? SR_X : 0);
    sr |= (cy ? SR_C : 0) | (ov ? SR_V : 0) | (v & h ? SR_N : 0) | (v ? 0 : SR_Z);
    c->sr = sr;
    return v;
}

static inline uint32_t abcd(M68K *c, uint32_t s, uint32_t d)
{
    uint32_t x = (c->sr & SR_X) ? 1 : 0;
    uint32_t lo = (d & 15) + (s & 15) + x, res = (d & 0xf0) + (s & 0xf0);
    if (lo > 9) lo += 6;
    res += lo;
    int cy = 0;
    if (res > 0x99) { res -= 0xa0; cy = 1; }
    res &= 0xff;
    uint32_t z = c->sr & SR_Z;
    c->sr = (c->sr & ~(uint32_t)(SR_X | SR_C | SR_Z | SR_N)) | (cy ? SR_X | SR_C : 0) | (res ? 0 : z) | (res & 0x80 ? SR_N : 0);
    return res;
}
static inline uint32_t sbcd(M68K *c, uint32_t s, uint32_t d)
{
    uint32_t x = (c->sr & SR_X) ? 1 : 0;
    int lo = (int)(d & 15) - (int)(s & 15) - (int)x, hi = (int)(d & 0xf0) - (int)(s & 0xf0);
    int cy = 0;
    if (lo < 0) { lo += 10; hi -= 0x10; }
    if (hi < 0) { hi += 0xa0; cy = 1; }
    uint32_t res = (uint32_t)(hi + lo) & 0xff;
    uint32_t z = c->sr & SR_Z;
    c->sr = (c->sr & ~(uint32_t)(SR_X | SR_C | SR_Z | SR_N)) | (cy ? SR_X | SR_C : 0) | (res ? 0 : z) | (res & 0x80 ? SR_N : 0);
    return res;
}

static inline int divu(M68K *c, uint32_t *dn, uint32_t s)
{
    s &= 0xffff;
    if (!s) return 0;
    uint32_t q = *dn / s, r = *dn % s;
    c->sr &= ~(uint32_t)(SR_C | SR_V);
    if (q > 0xffff) { c->sr |= SR_V; return 1; }
    *dn = (r << 16) | q;
    c->sr = (c->sr & ~(uint32_t)(SR_N | SR_Z)) | (q & 0x8000 ? SR_N : 0) | (q ? 0 : SR_Z);
    return 1;
}
static inline int divs(M68K *c, uint32_t *dn, uint32_t s)
{
    int32_t sv = (int16_t)s;
    if (!sv) return 0;
    int32_t dv = (int32_t)*dn;
    if (dv == INT32_MIN && sv == -1) { c->sr = (c->sr & ~(uint32_t)SR_C) | SR_V; return 1; }
    int32_t q = dv / sv, r = dv % sv;
    c->sr &= ~(uint32_t)(SR_C | SR_V);
    if (q < -32768 || q > 32767) { c->sr |= SR_V; return 1; }
    *dn = ((uint32_t)(r & 0xffff) << 16) | ((uint32_t)q & 0xffff);
    c->sr = (c->sr & ~(uint32_t)(SR_N | SR_Z)) | (q & 0x8000 ? SR_N : 0) | ((q & 0xffff) ? 0 : SR_Z);
    return 1;
}

#endif
