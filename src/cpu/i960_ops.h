/* Helpers used by the generated i960 code. Semantics follow MAME's i960 core. */
#ifndef I960_OPS_H
#define I960_OPS_H
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "i960.h"

static inline float u2f(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static inline uint32_t f2u(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
static inline double gd(I960 *c, int r) { uint64_t v = c->r[r] | ((uint64_t)c->r[r + 1] << 32); double d; memcpy(&d, &v, 8); return d; }
static inline void sd(I960 *c, int r, double d) { uint64_t v; memcpy(&v, &d, 8); c->r[r] = (uint32_t)v; c->r[r + 1] = (uint32_t)(v >> 32); }
static inline uint32_t rotl32(uint32_t v, uint32_t n) { return n ? (v << n) | (v >> (32 - n)) : v; }

static inline void cmpu(I960 *c, uint32_t a, uint32_t b) { c->ac = (c->ac & ~7u) | (a < b ? 4 : a == b ? 2 : 1); }
static inline void cmps(I960 *c, uint32_t a, uint32_t b) { int32_t x = (int32_t)a, y = (int32_t)b; c->ac = (c->ac & ~7u) | (x < y ? 4 : x == y ? 2 : 1); }
static inline void concmpu(I960 *c, uint32_t a, uint32_t b) { c->ac = (c->ac & ~7u) | (a <= b ? 2 : 1); }
static inline void concmps(I960 *c, uint32_t a, uint32_t b) { c->ac = (c->ac & ~7u) | ((int32_t)a <= (int32_t)b ? 2 : 1); }
static inline void cmpd(I960 *c, double a, double b) { c->ac &= ~7u; if (a < b) c->ac |= 4; else if (a == b) c->ac |= 2; else if (a > b) c->ac |= 1; }
static inline int scanbyte(uint32_t a, uint32_t b)
{
    return (a & 0xff000000u) == (b & 0xff000000u) || (a & 0x00ff0000u) == (b & 0x00ff0000u) ||
           (a & 0x0000ff00u) == (b & 0x0000ff00u) || (a & 0x000000ffu) == (b & 0x000000ffu);
}
static inline uint32_t shrdi(uint32_t t2, uint32_t t1)
{
    if (t1 >= 32) return 0;
    if ((int32_t)t2 < 0) return (uint32_t)(((int32_t)t2 >> t1) + ((t2 & ((1u << t1) - 1)) ? 1 : 0));
    return t2 >> t1;
}
/* Division: the hardware faults on /0 (and MAME's host would crash); return 0 instead. */
static inline uint32_t divi(uint32_t t2, uint32_t t1) { int32_t a = (int32_t)t2, b = (int32_t)t1; return (b == 0 || (b == -1 && a == INT32_MIN)) ? 0 : (uint32_t)(a / b); }
static inline uint32_t remi(uint32_t t2, uint32_t t1) { int32_t a = (int32_t)t2, b = (int32_t)t1; return (b == 0 || (b == -1 && a == INT32_MIN)) ? 0 : (uint32_t)(a % b); }
static inline uint32_t modi(uint32_t t2, uint32_t t1)
{
    int32_t s1 = (int32_t)t1, s2 = (int32_t)t2;
    if (s1 == 0 || (s1 == -1 && s2 == INT32_MIN)) return 0;
    int32_t d = s2 - (s2 / s1) * s1;
    if (((s1 ^ s2) < 0) && d != 0) d += s1;
    return (uint32_t)d;
}
/* round per AC bits 30-31, like MAME's round_to_int */
static inline double rnd(I960 *c, double v)
{
    switch ((c->ac >> 30) & 3) {
    case 0: return round(v);
    case 1: return floor(v);
    case 2: return ceil(v);
    default: return trunc(v);
    }
}
/* double -> integer like x86 cvttsd2si: NaN / out of range give the "integer indefinite" value */
static inline int32_t d2i32(double d) { return (d != d || d >= 2147483648.0 || d < -2147483648.0) ? INT32_MIN : (int32_t)d; }
static inline int64_t d2i64(double d) { return (d != d || d >= 9223372036854775808.0 || d < -9223372036854775808.0) ? INT64_MIN : (int64_t)d; }

void i960_movre(I960 *c, uint32_t opcode);

#endif
