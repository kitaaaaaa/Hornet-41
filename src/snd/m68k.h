/* Motorola 68000 state and runtime interface for the statically recompiled sound program. */
#ifndef M68K_H
#define M68K_H
#include <stdint.h>

typedef struct M68K {
    uint32_t d[8], a[8];      /* a[7] = active stack pointer */
    uint32_t osp;             /* the inactive stack pointer (USP in supervisor mode, SSP in user mode) */
    uint32_t pc;              /* resume / dispatch address */
    uint32_t sr;              /* T . S . . I2 I1 I0 . . . X N Z V C */
    int64_t cycles, next_event;
    int irq_level;            /* level asserted by the SCSP, 0 = none */
    int exc_nest;
    uint8_t *page[256];       /* 64 KB pages over the 24-bit bus: big-endian host pointers, NULL = I/O */
    uint8_t *wpage[256];
} M68K;

enum { SR_C = 1, SR_V = 2, SR_Z = 4, SR_N = 8, SR_X = 16, SR_S = 0x2000 };

/* I/O, implemented by the sound board */
uint32_t snd_io_read(M68K *c, uint32_t a, int size);
void     snd_io_write(M68K *c, uint32_t a, uint32_t v, int size);

static inline uint32_t mrd8(M68K *c, uint32_t a)
{
    a &= 0xffffff;
    uint8_t *p = c->page[a >> 16];
    return p ? p[a & 0xffff] : snd_io_read(c, a, 1);
}
static inline uint32_t mrd16(M68K *c, uint32_t a)
{
    a &= 0xffffff;
    uint8_t *p = c->page[a >> 16];
    if (p) { p += a & 0xffff; return ((uint32_t)p[0] << 8) | p[1]; }
    return snd_io_read(c, a, 2);
}
static inline uint32_t mrd32(M68K *c, uint32_t a) { return (mrd16(c, a) << 16) | mrd16(c, a + 2); }
static inline void mwr8(M68K *c, uint32_t a, uint32_t v)
{
    a &= 0xffffff;
    uint8_t *p = c->wpage[a >> 16];
    if (p) p[a & 0xffff] = (uint8_t)v; else snd_io_write(c, a, v & 0xff, 1);
}
static inline void mwr16(M68K *c, uint32_t a, uint32_t v)
{
    a &= 0xffffff;
    uint8_t *p = c->wpage[a >> 16];
    if (p) { p += a & 0xffff; p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
    else snd_io_write(c, a, v & 0xffff, 2);
}
static inline void mwr32(M68K *c, uint32_t a, uint32_t v) { mwr16(c, a, v >> 16); mwr16(c, a + 2, v); }

/* runtime (src/snd/m68k_rt.c) */
void m68k_reset(M68K *c);
void m68k_run_fn(M68K *c);                 /* run the compiled code at c->pc */
void m68k_run(M68K *c);                    /* top-level dispatch loop (never returns) */
void m68k_event(M68K *c);                  /* sound board scheduler + interrupts, at c->pc */
void m68k_call(M68K *c, uint32_t target, uint32_t ret);
void m68k_rte(M68K *c);
void m68k_set_sr(M68K *c, uint32_t v);     /* handles the supervisor-bit stack swap */
void m68k_stop(M68K *c, uint32_t sr, uint32_t next);
void m68k_trap(M68K *c, int vector, uint32_t next);
void m68k_fatal(M68K *c, uint32_t addr, const char *what);
void m68k_bad_entry(M68K *c, uint32_t fn);

typedef void (*m68k_fn)(M68K *c);
typedef struct { uint32_t addr; m68k_fn fn; } m68k_entry;
extern const m68k_entry m68k_entries[];
extern const int m68k_entry_count;

#define M68K_POLL(c, at) do { if ((c)->cycles >= (c)->next_event) { (c)->pc = (at); m68k_event(c); if ((c)->pc != (at)) return; } } while (0)

#endif
