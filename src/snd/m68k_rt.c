/* 68000 runtime for the recompiled sound program: dispatch, calls, exceptions, interrupts. */
#include <stdio.h>
#include <stdlib.h>
#include "m68k.h"

static const char *missing_log = "work/m68k_extra_entries.txt";

void m68k_set_sr(M68K *c, uint32_t v)
{
    v &= 0xa71f;
    if ((v ^ c->sr) & SR_S) {   /* swap active and other stack pointers */
        uint32_t t = c->a[7]; c->a[7] = c->osp; c->osp = t;
    }
    c->sr = v;
    c->next_event = 0;   /* the interrupt mask may have dropped */
}

void m68k_reset(M68K *c)
{
    for (int i = 0; i < 8; i++) c->d[i] = c->a[i] = 0;
    c->sr = 0x2700;
    c->a[7] = mrd32(c, 0);
    c->osp = 0;
    c->pc = mrd32(c, 4) & 0xffffff;
    c->exc_nest = 0;
}

static m68k_fn lookup(uint32_t a)
{
    int lo = 0, hi = m68k_entry_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (m68k_entries[mid].addr == a) return m68k_entries[mid].fn;
        if (m68k_entries[mid].addr < a) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

void m68k_run_fn(M68K *c)
{
    m68k_fn f = lookup(c->pc & 0xffffff);
    if (!f) {
        FILE *fl = fopen(missing_log, "a");
        if (fl) { fprintf(fl, "%x\n", c->pc & 0xffffff); fclose(fl); }
        fprintf(stderr, "m68k: no compiled code at %06x (added to %s; re-run the recompiler)\n", c->pc & 0xffffff, missing_log);
        exit(3);
    }
    f(c);
}

void m68k_run(M68K *c)
{
    for (;;) {
        if (c->cycles >= c->next_event) m68k_event(c);
        m68k_run_fn(c);
    }
}

void m68k_call(M68K *c, uint32_t target, uint32_t ret)
{
    c->a[7] -= 4;
    mwr32(c, c->a[7], ret);
    c->pc = target & 0xffffff;
    m68k_run_fn(c);
}

/* Exception entry: push PC and SR on the supervisor stack, enter supervisor mode, run the handler
 * nested until its RTE brings the nesting level back. */
static void exception(M68K *c, int vector, uint32_t ret, int level)
{
    uint32_t old = c->sr;
    m68k_set_sr(c, (c->sr | SR_S) & ~0x8000u);
    if (level >= 0) c->sr = (c->sr & ~0x0700u) | ((uint32_t)level << 8);
    c->a[7] -= 4; mwr32(c, c->a[7], ret);
    c->a[7] -= 2; mwr16(c, c->a[7], old);
    c->pc = mrd32(c, (uint32_t)vector * 4) & 0xffffff;
    int depth = ++c->exc_nest;
    c->cycles += 44;
    while (c->exc_nest >= depth) {
        if (c->cycles >= c->next_event) m68k_event(c);
        m68k_run_fn(c);
    }
    if (c->pc != ret) m68k_fatal(c, ret, "exception returned somewhere else");
}

void m68k_rte(M68K *c)
{
    uint32_t sr = mrd16(c, c->a[7]); c->a[7] += 2;
    c->pc = mrd32(c, c->a[7]) & 0xffffff; c->a[7] += 4;
    m68k_set_sr(c, sr);
    c->exc_nest--;
}

void m68k_trap(M68K *c, int vector, uint32_t next)
{
    fprintf(stderr, "m68k: exception vector %d at %06x\n", vector, next);
    exception(c, vector, next, -1);
    c->pc = next;
}

void snd_scheduler(M68K *c);   /* sound board: advances the SCSP to c->cycles, sets next_event, irq_level */

void m68k_event(M68K *c)
{
    snd_scheduler(c);
    int mask = (c->sr >> 8) & 7;
    if (c->irq_level > mask || c->irq_level == 7) {
        uint32_t resume = c->pc;
        exception(c, 24 + c->irq_level, resume, c->irq_level);
        c->pc = resume;
    }
}

void m68k_stop(M68K *c, uint32_t sr, uint32_t next)
{
    m68k_set_sr(c, sr);
    c->pc = next;
    /* idle until an interrupt above the mask is taken */
    for (;;) {
        int mask = (c->sr >> 8) & 7;
        if (c->irq_level > mask || c->irq_level == 7) { m68k_event(c); return; }
        c->cycles = c->next_event > c->cycles ? c->next_event : c->cycles + 4;
        snd_scheduler(c);
    }
}

void m68k_fatal(M68K *c, uint32_t addr, const char *what)
{
    fprintf(stderr, "m68k fatal at %06x: %s (pc %06x, sr %04x)\n", addr, what, c->pc, c->sr);
    exit(4);
}

void m68k_bad_entry(M68K *c, uint32_t fn)
{
    FILE *fl = fopen(missing_log, "a");
    if (fl) { fprintf(fl, "%x\n", c->pc & 0xffffff); fclose(fl); }
    fprintf(stderr, "m68k: %06x is not a resume point of %06x (added to %s)\n", c->pc, fn, missing_log);
    exit(3);
}
