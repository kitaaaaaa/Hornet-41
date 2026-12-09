/* Intel 80960KB state and runtime interface for the statically recompiled Motor Raid program.
 * Semantics follow MAME's i960 core. Local registers are always written to the frame on call and
 * read back on ret (a register cache of size 0), so code that rewrites frames (the game's task
 * switcher does) behaves as on hardware after a flushreg. */
#ifndef I960_H
#define I960_H
#include <stdint.h>
#include <string.h>

typedef struct I960 {
    uint32_t r[32];          /* r0-r15 = pfp, sp, rip, r3-r15; r16-r31 = g0-g15 (g15 = fp) */
    double fp[4];
    uint32_t ac, pc, ip, sat, prcb, icr;
    int64_t cycles, next_event;
    int irq_nest;
    uint8_t *rpage[0x10000]; /* 64 KB pages: direct host pointers, or NULL for MMIO */
    uint8_t *wpage[0x10000];
    void *host;
} I960;

enum { I960_PFP = 0, I960_SP = 1, I960_RIP = 2, I960_G14 = 30, I960_FP = 31 };

/* Memory-mapped I/O, implemented by the board. size = 1, 2 or 4. */
uint32_t m2_mmio_read(I960 *c, uint32_t a, int size);
void     m2_mmio_write(I960 *c, uint32_t a, uint32_t v, int size);
int      m2_mmio_burst(I960 *c, uint32_t a);   /* 1 if multi-word accesses step through addresses */

static inline uint32_t rd8(I960 *c, uint32_t a)  { uint8_t *p = c->rpage[a >> 16]; return p ? p[a & 0xffff] : m2_mmio_read(c, a, 1); }
static inline uint32_t rd16(I960 *c, uint32_t a) { uint8_t *p = c->rpage[a >> 16]; if (p && (a & 0xffff) <= 0xfffe) { uint16_t v; memcpy(&v, p + (a & 0xffff), 2); return v; } return m2_mmio_read(c, a, 2); }
static inline uint32_t rd32(I960 *c, uint32_t a) { uint8_t *p = c->rpage[a >> 16]; if (p && (a & 0xffff) <= 0xfffc) { uint32_t v; memcpy(&v, p + (a & 0xffff), 4); return v; } return m2_mmio_read(c, a, 4); }
static inline void wr8(I960 *c, uint32_t a, uint32_t v)  { uint8_t *p = c->wpage[a >> 16]; if (p) p[a & 0xffff] = (uint8_t)v; else m2_mmio_write(c, a, v & 0xff, 1); }
static inline void wr16(I960 *c, uint32_t a, uint32_t v) { uint8_t *p = c->wpage[a >> 16]; if (p && (a & 0xffff) <= 0xfffe) { uint16_t x = (uint16_t)v; memcpy(p + (a & 0xffff), &x, 2); } else m2_mmio_write(c, a, v & 0xffff, 2); }
static inline void wr32(I960 *c, uint32_t a, uint32_t v) { uint8_t *p = c->wpage[a >> 16]; if (p && (a & 0xffff) <= 0xfffc) memcpy(p + (a & 0xffff), &v, 4); else m2_mmio_write(c, a, v, 4); }
/* word i of an ldl/ldt/ldq/stl/stt/stq: non-burst devices (FIFOs) see the same address every time */
static inline uint32_t burst_addr(I960 *c, uint32_t a, int i) { return (c->rpage[a >> 16] || m2_mmio_burst(c, a)) ? a + 4u * (uint32_t)i : a; }

/* Runtime (src/cpu/i960_rt.c) */
void i960_reset(I960 *c);
void i960_call(I960 *c, uint32_t target, uint32_t ret);  /* call/callx: frame setup + run target */
void i960_ret(I960 *c);                                   /* ret: frame restore, sets c->ip */
void i960_calls(I960 *c, uint32_t n, uint32_t ret);
void i960_run_fn(I960 *c);                                /* run the compiled code at c->ip once */
void i960_run(I960 *c);                                   /* top-level dispatch loop */
void i960_event(I960 *c);                                 /* scheduler / interrupts, at c->ip */
void i960_synmov(I960 *c, uint32_t dst, uint32_t src);
int  i960_synmovq(I960 *c, uint32_t dst, uint32_t src);  /* 1 = control moved (IAC reinit) */
uint32_t i960_modpc(I960 *c, uint32_t mask, uint32_t val);
void i960_fatal(I960 *c, uint32_t addr, const char *what);
void i960_bad_entry(I960 *c, uint32_t fn);
void i960_set_irq_line(I960 *c, int line, int state);

typedef void (*i960_fn)(I960 *c);
typedef struct { uint32_t addr; i960_fn fn; } i960_entry;
extern const i960_entry i960_entries[];   /* generated, sorted by addr */
extern const int i960_entry_count;

#define I960_POLL(c, at) do { if ((c)->cycles >= (c)->next_event) { (c)->ip = (at); i960_event(c); if ((c)->ip != (at)) return; } } while (0)

#endif
