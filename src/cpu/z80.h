/* Z80 interpreter (documented instructions plus the common undocumented ones: IXH/IXL/IYH/IYL, SLL, DDCB/FDCB
 * register copies, IN (C) / OUT (C),0). Interrupt mode 1 only (the billboard firmware sets IM 1). Cycle counts are
 * the standard ones per instruction; memory and I/O wait states are not modelled. */
#ifndef Z80_H
#define Z80_H
#include <stdint.h>

typedef struct Z80 {
    uint8_t a, f, b, c, d, e, h, l;
    uint8_t a2, f2, b2, c2, d2, e2, h2, l2;
    uint16_t ix, iy, sp, pc;
    uint8_t i, r, iff1, iff2, im, halted, ei_delay, irq;
    int64_t cycles;
    void *ctx;
    uint8_t (*rd)(void *ctx, uint16_t a);
    void (*wr)(void *ctx, uint16_t a, uint8_t v);
    uint8_t (*in)(void *ctx, uint16_t port);
    void (*out)(void *ctx, uint16_t port, uint8_t v);
    int bad_op;                    /* set when an opcode the core does not know was met (none expected) */
} Z80;

void z80_reset(Z80 *z);
int  z80_step(Z80 *z);             /* one instruction (or interrupt acceptance); returns cycles */

#endif
