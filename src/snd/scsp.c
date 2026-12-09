/* Yamaha YMF292-F (SCSP) for the Motor Raid sound board.
 *
 * Behaviour follows MAME's scsp_device and SCSPDSP (src/devices/sound/scsp.cpp, scspdsp.cpp):
 * slot registers, envelope and LFO tables, interpolation and loops, FM ring buffer, effect DSP,
 * timers A/B/C, interrupt routing, MIDI FIFOs. Rewritten in C for this port; MAME's notice:
 *
 *   license:BSD-3-Clause
 *   copyright-holders:ElSemi, R. Belmont (thanks-to: kingshriek)
 *
 * Redistribution and use in source and binary forms, with or without modification, are permitted
 * provided that the BSD-3-Clause conditions are met: source redistributions keep this notice,
 * binary redistributions reproduce it in their documentation, and neither the names of the
 * copyright holders nor of contributors may be used to endorse derived products without
 * permission. THIS SOFTWARE IS PROVIDED "AS IS" WITHOUT WARRANTY OF ANY KIND.
 *
 * Changes from MAME: no device framework; timers run in 44.1 kHz samples; the 68000 interrupt
 * lines are a bitmask; sound memory is the board's 512 KB RAM (big-endian), unmapped above. */
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include "scsp.h"

#define SHIFT 12
#define LFO_SHIFT 8
#define EG_SHIFT 16
#define FIX(v) ((uint32_t)((float)(1 << SHIFT) * (v)))

enum { ATTACK, DECAY1, DECAY2, RELEASE };

typedef struct { int volume, state, AR, D1R, D2R, RR, DL; uint8_t EGHOLD; } EG;
typedef struct { uint16_t phase; uint32_t phase_step; const int *table; const int *scale; } LFO;
typedef struct {
    uint16_t r[0x10];           /* slot registers (word view) */
    uint8_t backwards, active;
    uint32_t cur_addr, nxt_addr, step;
    EG eg;
    LFO plfo, alfo;
} Slot;

/* slot register fields */
#define KEYONEX(s) ((s)->r[0] & 0x1000)
#define KEYONB(s)  ((s)->r[0] & 0x0800)
#define SBCTL(s)   (((s)->r[0] >> 9) & 3)
#define SSCTL(s)   (((s)->r[0] >> 7) & 3)
#define LPCTL(s)   (((s)->r[0] >> 5) & 3)
#define PCM8B(s)   ((s)->r[0] & 0x10)
#define SA(s)      ((((uint32_t)(s)->r[0] & 0xf) << 16) | (s)->r[1])
#define LSA(s)     ((s)->r[2])
#define LEA(s)     ((s)->r[3])
#define D2R(s)     (((s)->r[4] >> 11) & 0x1f)
#define D1R(s)     (((s)->r[4] >> 6) & 0x1f)
#define EGHOLD(s)  ((s)->r[4] & 0x20)
#define AR(s)      ((s)->r[4] & 0x1f)
#define LPSLNK(s)  ((s)->r[5] & 0x4000)
#define KRS(s)     (((s)->r[5] >> 10) & 0xf)
#define DL(s)      (((s)->r[5] >> 5) & 0x1f)
#define RR(s)      ((s)->r[5] & 0x1f)
#define STWINH(s)  ((s)->r[6] & 0x200)
#define SDIR(s)    ((s)->r[6] & 0x100)
#define TL(s)      ((s)->r[6] & 0xff)
#define MDL(s)     (((s)->r[7] >> 12) & 0xf)
#define MDXSL(s)   (((s)->r[7] >> 6) & 0x3f)
#define MDYSL(s)   ((s)->r[7] & 0x3f)
#define OCT(s)     (((s)->r[8] >> 11) & 0xf)
#define FNS(s)     ((s)->r[8] & 0x3ff)
#define LFOF(s)    (((s)->r[9] >> 10) & 0x1f)
#define PLFOWS(s)  (((s)->r[9] >> 8) & 3)
#define PLFOS(s)   (((s)->r[9] >> 5) & 7)
#define ALFOWS(s)  (((s)->r[9] >> 3) & 3)
#define ALFOS(s)   ((s)->r[9] & 7)
#define ISEL(s)    (((s)->r[10] >> 3) & 0xf)
#define IMXL(s)    ((s)->r[10] & 7)
#define DISDL(s)   (((s)->r[11] >> 13) & 7)
#define DIPAN(s)   (((s)->r[11] >> 8) & 0x1f)
#define EFSDL(s)   (((s)->r[11] >> 5) & 7)
#define EFPAN(s)   ((s)->r[11] & 0x1f)

static const double ARTimes[64] = { 100000, 100000, 8100.0, 6900.0, 6000.0, 4800.0, 4000.0, 3400.0, 3000.0, 2400.0, 2000.0, 1700.0, 1500.0,
    1200.0, 1000.0, 860.0, 760.0, 600.0, 500.0, 430.0, 380.0, 300.0, 250.0, 220.0, 190.0, 150.0, 130.0, 110.0, 95.0,
    76.0, 63.0, 55.0, 47.0, 38.0, 31.0, 27.0, 24.0, 19.0, 15.0, 13.0, 12.0, 9.4, 7.9, 6.8, 6.0, 4.7, 3.8, 3.4, 3.0, 2.4,
    2.0, 1.8, 1.6, 1.3, 1.1, 0.93, 0.85, 0.65, 0.53, 0.44, 0.40, 0.35, 0.0, 0.0 };
static const double DRTimes[64] = { 100000, 100000, 118200.0, 101300.0, 88600.0, 70900.0, 59100.0, 50700.0, 44300.0, 35500.0, 29600.0, 25300.0, 22200.0, 17700.0,
    14800.0, 12700.0, 11100.0, 8900.0, 7400.0, 6300.0, 5500.0, 4400.0, 3700.0, 3200.0, 2800.0, 2200.0, 1800.0, 1600.0, 1400.0, 1100.0,
    920.0, 790.0, 690.0, 550.0, 460.0, 390.0, 340.0, 270.0, 230.0, 200.0, 170.0, 140.0, 110.0, 98.0, 85.0, 68.0, 57.0, 49.0, 43.0, 34.0,
    28.0, 25.0, 22.0, 18.0, 14.0, 12.0, 11.0, 8.5, 7.1, 6.1, 5.4, 4.3, 3.6, 3.1 };
static const float SDLT[8] = { -1000000.0f, -36.0f, -30.0f, -24.0f, -18.0f, -12.0f, -6.0f, 0.0f };
static const float LFOFreq[32] = { 0.17f, 0.19f, 0.23f, 0.27f, 0.34f, 0.39f, 0.45f, 0.55f, 0.68f, 0.78f, 0.92f, 1.10f, 1.39f, 1.60f, 1.87f, 2.27f,
    2.87f, 3.31f, 3.92f, 4.79f, 6.15f, 7.18f, 8.60f, 10.8f, 14.4f, 17.2f, 21.5f, 28.7f, 43.1f, 57.4f, 86.1f, 172.3f };
static const float ASCALE[8] = { 0.0f, 0.4f, 0.8f, 1.5f, 3.0f, 6.0f, 12.0f, 24.0f };
static const float PSCALE[8] = { 0.0f, 7.0f, 13.5f, 27.0f, 55.0f, 112.0f, 230.0f, 494.0f };

/* ---- DSP context ---- */
typedef struct {
    uint32_t RBP, RBL;
    int16_t COEF[64];
    uint16_t MADRS[32];
    uint16_t MPRO[128 * 4];
    int32_t TEMP[128], MEMS[32];
    uint32_t DEC;
    int32_t MIXS[16];
    int16_t EXTS[2];
    int16_t EFREG[16];
    int stopped, last_step;
} DSP;

static struct {
    uint8_t *ram;
    uint16_t regs[0x18];       /* common registers 0x400-0x42f (word view) */
    Slot slots[32];
    int16_t ringbuf[128];
    uint8_t bufptr;
    uint32_t irq_tima, irq_timbc, irq_midi, irq_cpu, irq_dma;
    uint8_t latched_mslc;
    uint16_t latched_mslc_data;
    uint8_t midi_out[32], mo_w, mo_r;
    int mi_overflow;
    uint8_t midi_in[32], mi_w, mi_r;
    int32_t eg_table[0x400];
    int lpan[0x10000], rpan[0x10000];
    int tim_pris[3], tim_cnt[3];
    int tim_left[3];            /* samples until the timer fires; 0 = stopped */
    int artable[64], drtable[64];
    DSP dsp;
    int plfo_tri[256], plfo_sqr[256], plfo_saw[256], plfo_noi[256];
    int alfo_tri[256], alfo_sqr[256], alfo_saw[256], alfo_noi[256];
    int pscales[8][256], ascales[8][256];
    int16_t *rbufdst;
    uint32_t rng;
    struct { uint32_t dmea; uint16_t drga, dtlg; uint8_t dgate, ddir; } dma;
} S;

uint32_t scsp_irq_lines;
volatile long scsp_midi_overflows;

static uint32_t rnd(void) { S.rng = S.rng * 1103515245u + 12345u; return S.rng >> 8; }
static void irq(uint32_t level, int state)
{
    if (state) scsp_irq_lines |= 1u << level;
    else scsp_irq_lines &= ~(1u << level);
}
static uint8_t mem8(uint32_t a) { a &= 0xfffff; return a < 0x80000 ? S.ram[a] : 0; }
static uint16_t mem16(uint32_t a) { a &= 0xffffe; return a < 0x80000 ? (uint16_t)((S.ram[a] << 8) | S.ram[a + 1]) : 0; }
static void wmem16(uint32_t a, uint16_t v) { a &= 0xffffe; if (a < 0x80000) { S.ram[a] = (uint8_t)(v >> 8); S.ram[a + 1] = (uint8_t)v; } }

/* ---------------- DSP ---------------- */
static uint16_t dsp_pack(int32_t val)
{
    int sign = (val >> 23) & 1;
    uint32_t temp = (uint32_t)(val ^ (val << 1)) & 0xffffff;
    int exponent = 0;
    for (int k = 0; k < 12; k++) { if (temp & 0x800000) break; temp <<= 1; exponent++; }
    if (exponent < 12) val = (val << exponent) & 0x3fffff; else val <<= 11;
    val >>= 11;
    val &= 0x7ff;
    val |= sign << 15;
    val |= exponent << 11;
    return (uint16_t)val;
}
static int32_t dsp_unpack(uint16_t val)
{
    int sign = (val >> 15) & 1, exponent = (val >> 11) & 0xf, mantissa = val & 0x7ff;
    int32_t uval = mantissa << 11;
    if (exponent > 11) { exponent = 11; uval |= sign << 22; }
    else uval |= (sign ^ 1) << 22;
    uval |= sign << 23;
    uval = (int32_t)((uint32_t)uval << 8) >> 8;
    uval >>= exponent;
    return uval;
}
static int32_t sext24(int32_t v) { return (int32_t)((uint32_t)v << 8) >> 8; }
static int32_t sext13(int32_t v) { return (int32_t)((uint32_t)v << 19) >> 19; }
static int32_t clamp24(int32_t v) { return v < -0x800000 ? -0x800000 : v > 0x7fffff ? 0x7fffff : v; }

static void dsp_step(DSP *d)
{
    if (d->stopped) return;
    memset(d->EFREG, 0, sizeof d->EFREG);
    int32_t ACC = 0, MEMVAL = 0, FRC_REG = 0, Y_REG = 0;
    uint32_t ADRS_REG = 0;
    for (int step = 0; step < d->last_step; ++step) {
        uint16_t *ip = d->MPRO + step * 4;
        uint32_t TRA = (ip[0] >> 8) & 0x7f, TWT = (ip[0] >> 7) & 1, TWA = ip[0] & 0x7f;
        uint32_t XSEL = (ip[1] >> 15) & 1, YSEL = (ip[1] >> 13) & 3, IRA = (ip[1] >> 6) & 0x3f, IWT = (ip[1] >> 5) & 1, IWA = ip[1] & 0x1f;
        uint32_t TABLE = (ip[2] >> 15) & 1, MWT = (ip[2] >> 14) & 1, MRD = (ip[2] >> 13) & 1, EWT = (ip[2] >> 12) & 1, EWA = (ip[2] >> 8) & 0xf;
        uint32_t ADRL = (ip[2] >> 7) & 1, FRCL = (ip[2] >> 6) & 1, SHF = (ip[2] >> 4) & 3, YRL = (ip[2] >> 3) & 1;
        uint32_t NEGB = (ip[2] >> 2) & 1, ZERO = (ip[2] >> 1) & 1, BSEL = ip[2] & 1;
        uint32_t NOFL = (ip[3] >> 15) & 1, COEF = (ip[3] >> 9) & 0x3f, MASA = (ip[3] >> 2) & 0x1f, ADREB = (ip[3] >> 1) & 1, NXADR = ip[3] & 1;
        int32_t INPUTS;
        if (IRA <= 0x1f) INPUTS = d->MEMS[IRA];
        else if (IRA <= 0x2f) INPUTS = d->MIXS[IRA - 0x20] << 4;
        else if (IRA <= 0x31) INPUTS = d->EXTS[IRA - 0x30] << 8;
        else return;
        INPUTS = sext24(INPUTS);
        if (IWT) { d->MEMS[IWA] = MEMVAL; if (IRA == IWA) INPUTS = MEMVAL; }
        int32_t B;
        if (!ZERO) {
            B = BSEL ? ACC : sext24(d->TEMP[(TRA + d->DEC) & 0x7f]);
            if (NEGB) B = 0 - B;
        } else B = 0;
        int32_t X = XSEL ? INPUTS : sext24(d->TEMP[(TRA + d->DEC) & 0x7f]);
        int32_t Y = 0;
        if (YSEL == 0) Y = FRC_REG;
        else if (YSEL == 1) Y = d->COEF[COEF] >> 3;
        else if (YSEL == 2) Y = (Y_REG >> 11) & 0x1fff;
        else Y = (Y_REG >> 4) & 0x0fff;
        if (YRL) Y_REG = INPUTS;
        int32_t SHIFTED;
        if (SHF == 0) SHIFTED = clamp24(ACC);
        else if (SHF == 1) SHIFTED = clamp24(ACC * 2);
        else if (SHF == 2) SHIFTED = sext24(ACC * 2);
        else SHIFTED = sext24(ACC);
        Y = sext13(Y);
        int64_t v = ((int64_t)X * (int64_t)Y) >> 12;
        ACC = (int32_t)(v + B);
        if (TWT) d->TEMP[(TWA + d->DEC) & 0x7f] = SHIFTED;
        if (FRCL) FRC_REG = (SHF == 3) ? (SHIFTED & 0x0fff) : ((SHIFTED >> 11) & 0x1fff);
        if (MRD || MWT) {
            uint32_t ADDR = d->MADRS[MASA];
            if (!TABLE) ADDR += d->DEC;
            if (ADREB) ADDR += ADRS_REG & 0x0fff;
            if (NXADR) ADDR++;
            if (!TABLE) ADDR &= d->RBL - 1; else ADDR &= 0xffff;
            ADDR += d->RBP << 12;
            ADDR <<= 1;
            if (MRD && (step & 1)) MEMVAL = NOFL ? (int32_t)(mem16(ADDR) << 8) : dsp_unpack(mem16(ADDR));
            if (MWT && (step & 1)) wmem16(ADDR, NOFL ? (uint16_t)(SHIFTED >> 8) : dsp_pack(SHIFTED));
        }
        if (ADRL) ADRS_REG = (SHF == 3) ? ((uint32_t)(SHIFTED >> 12) & 0xfff) : (uint32_t)(INPUTS >> 16);
        if (EWT) d->EFREG[EWA] += (int16_t)(SHIFTED >> 8);
    }
    --d->DEC;
    memset(d->MIXS, 0, sizeof d->MIXS);
}

static void dsp_start(DSP *d)
{
    d->stopped = 0;
    int i;
    for (i = 127; i >= 0; --i) {
        uint16_t *ip = d->MPRO + i * 4;
        if (ip[0] || ip[1] || ip[2] || ip[3]) break;
    }
    d->last_step = i + 1;
}

/* ---------------- interrupts ---------------- */
static uint8_t decode_sci(int n)
{
    return (uint8_t)(((S.regs[0x24 / 2] >> n) & 1) | (((S.regs[0x26 / 2] >> n) & 1) << 1) | (((S.regs[0x28 / 2] >> n) & 1) << 2));
}

static void check_pending_irq(void)
{
    uint32_t pend = S.regs[0x20 / 2], en = S.regs[0x1e / 2];
    if (S.mi_w != S.mi_r) { S.regs[0x20 / 2] |= 8; pend |= 8; }
    if (!pend) return;
    if (pend & en & 0x20) { irq(S.irq_cpu, 1); return; }
    if ((pend & 0x40) && (en & 0x40)) { irq(S.irq_tima, 1); return; }
    if ((pend & 0x80) && (en & 0x80)) { irq(S.irq_timbc, 1); return; }
    if ((pend & 0x100) && (en & 0x100)) { irq(S.irq_timbc, 1); return; }
    if ((pend & 8) && (en & 8)) { irq(S.irq_midi, 1); return; }
    irq(0, 0);
}

static void reset_interrupts(void)
{
    uint32_t reset = S.regs[0x22 / 2];
    if (reset & 0x40) irq(S.irq_tima, 0);
    if (reset & 0x180) irq(S.irq_timbc, 0);
    if (reset & 0x20) { S.regs[0x20 / 2] &= ~0x20; irq(S.irq_cpu, 0); }
    if (reset & 0x8) irq(S.irq_midi, 0);
    check_pending_irq();
}

static void timer_fire(int t)
{
    static const uint16_t bit[3] = { 0x40, 0x80, 0x100 };
    S.tim_cnt[t] = 0xffff;
    S.regs[0x20 / 2] |= bit[t];
    S.regs[(0x18 + 2 * t) / 2] = (uint16_t)((S.regs[(0x18 + 2 * t) / 2] & 0xff00) | (S.tim_cnt[t] >> 8));
    check_pending_irq();
}

/* ---------------- envelope / LFO ---------------- */
static int get_ar(int base, int R) { int r = base + (R << 1); return S.artable[r < 0 ? 0 : r > 63 ? 63 : r]; }
static int get_dr(int base, int R) { int r = base + (R << 1); return S.drtable[r < 0 ? 0 : r > 63 ? 63 : r]; }

static void compute_eg(Slot *s)
{
    int octave = (OCT(s) ^ 8) - 8;
    int rate = KRS(s) != 0xf ? octave + 2 * KRS(s) + ((FNS(s) >> 9) & 1) : 0;
    s->eg.volume = 0x17f << EG_SHIFT;
    s->eg.AR = get_ar(rate, AR(s));
    s->eg.D1R = get_dr(rate, D1R(s));
    s->eg.D2R = get_dr(rate, D2R(s));
    s->eg.RR = get_dr(rate, RR(s));
    s->eg.DL = 0x1f - DL(s);
    s->eg.EGHOLD = EGHOLD(s) ? 1 : 0;
}

static void stop_slot(Slot *s, int keyoff)
{
    if (keyoff) s->eg.state = RELEASE;
    else s->active = 0;
    s->r[0] &= ~0x800;
}

static int eg_update(Slot *s)
{
    switch (s->eg.state) {
    case ATTACK:
        s->eg.volume += s->eg.AR;
        if (s->eg.volume >= (0x3ff << EG_SHIFT)) {
            if (!LPSLNK(s)) {
                s->eg.state = DECAY1;
                if (s->eg.D1R >= (1024 << EG_SHIFT)) s->eg.state = DECAY2;
            }
            s->eg.volume = 0x3ff << EG_SHIFT;
        }
        if (s->eg.EGHOLD) return 0x3ff << (SHIFT - 10);
        break;
    case DECAY1:
        s->eg.volume -= s->eg.D1R;
        if (s->eg.volume <= 0) s->eg.volume = 0;
        if (s->eg.volume >> (EG_SHIFT + 5) <= s->eg.DL) s->eg.state = DECAY2;
        break;
    case DECAY2:
        if (D2R(s) == 0) return (s->eg.volume >> EG_SHIFT) << (SHIFT - 10);
        s->eg.volume -= s->eg.D2R;
        if (s->eg.volume <= 0) s->eg.volume = 0;
        break;
    case RELEASE:
        s->eg.volume -= s->eg.RR;
        if (s->eg.volume <= 0) { s->eg.volume = 0; stop_slot(s, 0); }
        break;
    default:
        return 1 << SHIFT;
    }
    return (s->eg.volume >> EG_SHIFT) << (SHIFT - 10);
}

static uint32_t pitch_step(Slot *s)
{
    int octave = (OCT(s) ^ 8) - 8 + SHIFT - 10;
    uint32_t fn = FNS(s) + (1 << 10);
    return octave >= 0 ? fn << octave : fn >> -octave;
}

#define LFIX(v) ((uint32_t)((float)(1 << LFO_SHIFT) * (v)))
#define DB(v) LFIX(powf(10.0f, (v) / 20.0f))
#define CENTS(v) LFIX(powf(2.0f, (v) / 1200.0f))

static void lfo_compute(LFO *l, uint32_t f, uint32_t ws, uint32_t sc, int alfo)
{
    float step = LFOFreq[f] * 256.0f / 44100.0f;
    l->phase_step = (uint32_t)((float)(1 << LFO_SHIFT) * step);
    if (alfo) {
        const int *t[4] = { S.alfo_saw, S.alfo_sqr, S.alfo_tri, S.alfo_noi };
        l->table = t[ws]; l->scale = S.ascales[sc];
    } else {
        const int *t[4] = { S.plfo_saw, S.plfo_sqr, S.plfo_tri, S.plfo_noi };
        l->table = t[ws]; l->scale = S.pscales[sc];
    }
}
static void compute_lfo(Slot *s)
{
    if (PLFOS(s)) lfo_compute(&s->plfo, LFOF(s), PLFOWS(s), PLFOS(s), 0);
    if (ALFOS(s)) lfo_compute(&s->alfo, LFOF(s), ALFOWS(s), ALFOS(s), 1);
}
static int32_t plfo_step(LFO *l) { l->phase = (uint16_t)(l->phase + l->phase_step); int p = l->table[l->phase >> LFO_SHIFT]; return l->scale[p + 128] << (SHIFT - LFO_SHIFT); }
static int32_t alfo_step(LFO *l) { l->phase = (uint16_t)(l->phase + l->phase_step); int p = l->table[l->phase >> LFO_SHIFT]; return l->scale[p] << (SHIFT - LFO_SHIFT); }

static void start_slot(Slot *s)
{
    s->active = 1;
    s->cur_addr = 0;
    s->nxt_addr = 1 << SHIFT;
    s->step = pitch_step(s);
    compute_eg(s);
    s->eg.state = ATTACK;
    s->eg.volume = 0x17f << EG_SHIFT;
    s->backwards = 0;
    compute_lfo(s);
}

/* ---------------- registers ---------------- */
static void exec_dma(void);

static void update_slot_reg(int sn, int r)
{
    Slot *s = &S.slots[sn];
    switch (r & 0x3f) {
    case 0: case 1:
        if (KEYONEX(s)) {
            for (int i = 0; i < 32; i++) {
                Slot *s2 = &S.slots[i];
                if (KEYONB(s2) && s2->eg.state == RELEASE) start_slot(s2);
                if (!KEYONB(s2)) stop_slot(s2, 1);
            }
            s->r[0] &= ~0x1000;
        }
        break;
    case 0x10: case 0x11: s->step = pitch_step(s); break;
    case 0xa: case 0xb: s->eg.RR = get_dr(0, RR(s)); s->eg.DL = 0x1f - DL(s); break;
    case 0x12: case 0x13: compute_lfo(s); break;
    }
}

static void timer_setup(int t)
{
    uint16_t v = S.regs[(0x18 + 2 * t) / 2];
    S.tim_pris[t] = 1 << ((v >> 8) & 7);
    S.tim_cnt[t] = (v & 0xff) << 8;
    /* MAME: fires after (255 - count) * prescale samples */
    if ((v & 0xff) != 255) S.tim_left[t] = (255 - (v & 0xff)) * S.tim_pris[t];
}

static void update_reg(int reg)
{
    switch (reg & 0x3f) {
    case 0x2: case 0x3:
        S.dsp.RBL = (8 * 1024) << ((S.regs[1] >> 7) & 3);
        S.dsp.RBP = S.regs[1] & 0x3f;
        break;
    case 0x6: case 0x7:
        S.midi_out[S.mo_w++] = (uint8_t)(S.regs[0x6 / 2] & 0xff);
        S.mo_w &= 31;
        break;
    case 0x8: case 0x9:
        S.latched_mslc = (uint8_t)((S.regs[0x8 / 2] & 0xf800) >> 11);
        break;
    case 0x12: case 0x13: S.dma.dmea = (S.regs[0x12 / 2] & 0xfffe) | (S.dma.dmea & 0xf0000); break;
    case 0x14: case 0x15:
        S.dma.dmea = ((uint32_t)(S.regs[0x14 / 2] & 0xf000) << 4) | (S.dma.dmea & 0xfffe);
        S.dma.drga = S.regs[0x14 / 2] & 0x0ffe;
        break;
    case 0x16: case 0x17:
        S.dma.dtlg = S.regs[0x16 / 2] & 0x0ffe;
        S.dma.ddir = (S.regs[0x16 / 2] & 0x2000) >> 13;
        S.dma.dgate = (S.regs[0x16 / 2] & 0x4000) >> 14;
        if (S.regs[0x16 / 2] & 0x1000) exec_dma();
        break;
    case 0x18: case 0x19: timer_setup(0); break;
    case 0x1a: case 0x1b: timer_setup(1); break;
    case 0x1c: case 0x1d: timer_setup(2); break;
    case 0x1e: case 0x1f: check_pending_irq(); break;
    case 0x20: case 0x21:
        if (S.regs[0x1e / 2] & S.regs[0x20 / 2] & 0x20) check_pending_irq();
        break;
    case 0x22: case 0x23:
        S.regs[0x20 / 2] &= ~S.regs[0x22 / 2];
        reset_interrupts();
        if (S.tim_cnt[0] == 0xffff) S.regs[0x20 / 2] |= 0x40;
        if (S.tim_cnt[1] == 0xffff) S.regs[0x20 / 2] |= 0x80;
        if (S.tim_cnt[2] == 0xffff) S.regs[0x20 / 2] |= 0x100;
        break;
    case 0x24: case 0x25: case 0x26: case 0x27: case 0x28: case 0x29:
        S.irq_tima = decode_sci(6); S.irq_timbc = decode_sci(7); S.irq_midi = decode_sci(3);
        S.irq_cpu = decode_sci(5); S.irq_dma = decode_sci(4);
        break;
    }
}

static void update_reg_read(int reg, uint16_t read_mask)
{
    switch (reg & 0x3f) {
    case 4: case 5: {
        uint16_t v = S.midi_in[S.mi_r];
        if (((S.mo_w + 1) & 31) == S.mo_r) v |= 0x1000;
        if (S.mo_r == S.mo_w) v |= 0x0800;
        if (S.mi_overflow) v |= 0x0400;
        if (((S.mi_w + 1) & 31) == S.mi_r) v |= 0x0200;
        if (S.mi_r == S.mi_w) v |= 0x0100;
        S.regs[0x4 / 2] = v;
        if (read_mask & 0x00ff) {   /* reading MIBUF takes the byte */
            S.mi_overflow = 0;
            if (S.mi_r != S.mi_w) S.mi_r = (S.mi_r + 1) & 31;
            if (S.mi_r == S.mi_w) { irq(S.irq_midi, 0); S.regs[0x20 / 2] &= ~8; }
        }
        break;
    }
    case 8: case 9: {
        /* CA / SGC / EG of the monitored slot. MAME latches this once per output sample, but the
         * sound program selects a slot (MSLC) and reads it back about 100 cycles later to decide
         * which half of a streaming buffer to refill; a per-sample latch would still show the
         * previously selected slot. Report the selected slot's current state instead. */
        static int old = -1;
        if (old < 0) old = getenv("M2_OLD_MSLC") != NULL;   /* A/B test: MAME's per-sample latch */
        if (old) { S.regs[0x8 / 2] = S.latched_mslc_data; break; }
        Slot *m = &S.slots[S.latched_mslc];
        uint32_t sgc = (uint32_t)m->eg.state & 3, ca = (m->cur_addr >> (SHIFT + 12)) & 0xf;
        uint32_t eg = (uint32_t)(0x1f - (m->eg.volume >> (EG_SHIFT + 5))) & 0x1f;
        S.regs[0x8 / 2] = (uint16_t)((ca << 7) | (sgc << 5) | eg);
        break;
    }
    }
}

static void w16(uint32_t addr, uint16_t val)
{
    addr &= 0xffff;
    if (addr < 0x400) {
        int sn = (int)(addr / 0x20);
        S.slots[sn].r[(addr & 0x1f) / 2] = val;
        update_slot_reg(sn, addr & 0x1f);
    } else if (addr < 0x600) {
        if (addr < 0x430) {
            if (addr == 0x420 || addr == 0x42e) S.regs[(addr & 0x3f) / 2] |= val & 0x20;
            else S.regs[(addr & 0x3f) / 2] = val;
            update_reg(addr & 0x3f);
        }
    } else if (addr < 0x700) S.ringbuf[(addr - 0x600) / 2] = (int16_t)val;
    else if (addr < 0x780) S.dsp.COEF[(addr - 0x700) / 2] = (int16_t)val;
    else if (addr < 0x7c0) S.dsp.MADRS[(addr - 0x780) / 2] = val;
    else if (addr < 0x800) { /* not a MADRS mirror */ }
    else if (addr < 0xc00) {
        S.dsp.MPRO[(addr - 0x800) / 2] = val;
        if (addr == 0xbf0) dsp_start(&S.dsp);
    }
}

static uint16_t r16(uint32_t addr, uint16_t read_mask)
{
    addr &= 0xffff;
    if (addr < 0x400) return S.slots[addr / 0x20].r[(addr & 0x1f) / 2];
    if (addr < 0x600) {
        if (addr < 0x430) { update_reg_read(addr & 0x3f, read_mask); return S.regs[(addr & 0x3f) / 2]; }
        return 0;
    }
    if (addr < 0x700) return (uint16_t)S.ringbuf[(addr - 0x600) / 2];
    if (addr < 0x780) return (uint16_t)S.dsp.COEF[(addr - 0x700) / 2];
    if (addr < 0x7c0) return S.dsp.MADRS[(addr - 0x780) / 2];
    if (addr < 0x800) return S.dsp.MADRS[(addr - 0x7c0) / 2];
    if (addr < 0xc00) return S.dsp.MPRO[(addr - 0x800) / 2];
    if (addr < 0xe00) return (addr & 2) ? (uint16_t)(S.dsp.TEMP[(addr >> 2) & 0x7f] & 0xffff) : (uint16_t)(S.dsp.TEMP[(addr >> 2) & 0x7f] >> 16);
    if (addr < 0xe80) return (addr & 2) ? (uint16_t)(S.dsp.MEMS[(addr >> 2) & 0x1f] & 0xffff) : (uint16_t)(S.dsp.MEMS[(addr >> 2) & 0x1f] >> 16);
    if (addr < 0xec0) return (addr & 2) ? (uint16_t)(S.dsp.MIXS[(addr >> 2) & 0xf] & 0xffff) : (uint16_t)(S.dsp.MIXS[(addr >> 2) & 0xf] >> 16);
    if (addr < 0xee0) return (uint16_t)S.dsp.EFREG[(addr - 0xec0) / 2];
    if (addr < 0xee4) return (uint16_t)S.dsp.EXTS[(addr - 0xee0) / 2];
    return 0;
}

static void exec_dma(void)
{
    uint16_t saved[3];
    if (!S.dma.ddir) for (int i = 0; i < 3; i++) saved[i] = S.regs[(0x12 + i * 2) / 2];
    for (int i = 0; i < S.dma.dtlg; i += 2) {
        if (S.dma.ddir) {
            wmem16(S.dma.dmea, S.dma.dgate ? 0 : r16(S.dma.drga, 0));
            S.dma.dmea += 2;
            if (!S.dma.dgate) S.dma.drga += 2;
        } else {
            w16(S.dma.drga, S.dma.dgate ? 0 : mem16(S.dma.dmea));
            S.dma.drga += 2;
            if (!S.dma.dgate) S.dma.dmea += 2;
        }
    }
    if (!S.dma.ddir) for (int i = 0; i < 3; i++) S.regs[(0x12 + i * 2) / 2] = saved[i];
    S.regs[0x16 / 2] &= ~0x1000;
    if (S.regs[0x1e / 2] & 0x10) irq(S.irq_dma, 1);
}

uint16_t scsp_read(uint32_t offset_words, uint16_t mem_mask)
{
    return r16(offset_words * 2, mem_mask);
}

void scsp_write(uint32_t offset_words, uint16_t data, uint16_t mem_mask)
{
    uint16_t tmp = r16(offset_words * 2, 0);   /* merge without a read's side effects */
    tmp = (uint16_t)((tmp & ~mem_mask) | (data & mem_mask));
    w16(offset_words * 2, tmp);
}

/* ---------------- MIDI ---------------- */
void scsp_midi_in(uint8_t b)
{
    if (((S.mi_w + 1) & 31) == S.mi_r) { S.mi_overflow = 1; scsp_midi_overflows++; }
    else { S.midi_in[S.mi_w++] = b; S.mi_w &= 31; }
    check_pending_irq();
}

int scsp_midi_out(void)
{
    if (S.mo_r == S.mo_w) return -1;
    int b = S.midi_out[S.mo_r];
    S.mo_r = (S.mo_r + 1) & 31;
    return b;
}

/* ---------------- synthesis ---------------- */
static int32_t update_slot(Slot *s)
{
    if (SSCTL(s) == 3) return 0;
    int32_t sample = 0;
    int step = (int)s->step;
    uint32_t addr1, addr2;
    if (PLFOS(s)) { step = step * plfo_step(&s->plfo); step >>= SHIFT; }
    if (PCM8B(s)) { addr1 = s->cur_addr >> SHIFT; addr2 = s->nxt_addr >> SHIFT; }
    else { addr1 = (s->cur_addr >> (SHIFT - 1)) & ~1u; addr2 = (s->nxt_addr >> (SHIFT - 1)) & ~1u; }
    if (MDL(s) || MDXSL(s) || MDYSL(s)) {
        int32_t smp = (S.ringbuf[(S.bufptr + MDXSL(s)) & 63] + S.ringbuf[(S.bufptr + MDYSL(s)) & 63]) / 2;
        smp <<= 0xa;
        smp >>= 0x1a - MDL(s);
        if (!PCM8B(s)) smp <<= 1;
        addr1 += (uint32_t)smp; addr2 += (uint32_t)smp;
    }
    if (SSCTL(s) == 0) {
        int32_t fpart = (int32_t)(s->cur_addr & ((1 << SHIFT) - 1));
        if (PCM8B(s)) {
            int8_t p1 = (int8_t)mem8(SA(s) + addr1), p2 = (int8_t)mem8(SA(s) + addr2);
            sample = ((p1 << 8) * ((1 << SHIFT) - fpart) + (p2 << 8) * fpart) >> SHIFT;
        } else {
            int16_t p1 = (int16_t)mem16(SA(s) + addr1), p2 = (int16_t)mem16(SA(s) + addr2);
            sample = (p1 * ((1 << SHIFT) - fpart) + p2 * fpart) >> SHIFT;
        }
    } else if (SSCTL(s) == 1) sample = (int16_t)(rnd() & 0xffff);
    else sample = 0;
    if (SBCTL(s) & 1) sample ^= 0x7fff;
    if (SBCTL(s) & 2) sample = (int16_t)(sample ^ 0x8000);

    if (s->backwards) s->cur_addr -= (uint32_t)step; else s->cur_addr += (uint32_t)step;
    s->nxt_addr = s->cur_addr + (1 << SHIFT);
    addr1 = s->cur_addr >> SHIFT;
    addr2 = s->nxt_addr >> SHIFT;
    if (addr1 >= LSA(s) && !s->backwards && LPSLNK(s) && s->eg.state == ATTACK) s->eg.state = DECAY1;

    uint32_t *addr[2] = { &addr1, &addr2 }, *saddr[2] = { &s->cur_addr, &s->nxt_addr };
    for (int k = 0; k < 2; k++) {
        int32_t rem;
        switch (LPCTL(s)) {
        case 0:
            if (*addr[k] >= LSA(s) && *addr[k] >= LEA(s)) stop_slot(s, 0);
            break;
        case 1:
            if (*addr[k] >= LEA(s)) { rem = (int32_t)(*saddr[k] - ((uint32_t)LEA(s) << SHIFT)); *saddr[k] = ((uint32_t)LSA(s) << SHIFT) + (uint32_t)rem; }
            break;
        case 2:
            if (*addr[k] >= LSA(s) && !s->backwards) {
                rem = (int32_t)(*saddr[k] - ((uint32_t)LSA(s) << SHIFT));
                *saddr[k] = ((uint32_t)LEA(s) << SHIFT) - (uint32_t)rem;
                s->backwards = 1;
            } else if ((*addr[k] < LSA(s) || (*saddr[k] & 0x80000000u)) && s->backwards) {
                rem = (int32_t)(((uint32_t)LSA(s) << SHIFT) - *saddr[k]);
                *saddr[k] = ((uint32_t)LEA(s) << SHIFT) - (uint32_t)rem;
            }
            break;
        case 3:
            if (*addr[k] >= LEA(s)) {
                rem = (int32_t)(*saddr[k] - ((uint32_t)LEA(s) << SHIFT));
                *saddr[k] = ((uint32_t)LEA(s) << SHIFT) - (uint32_t)rem;
                s->backwards = 1;
            } else if ((*addr[k] < LSA(s) || (*saddr[k] & 0x80000000u)) && s->backwards) {
                rem = (int32_t)(((uint32_t)LSA(s) << SHIFT) - *saddr[k]);
                *saddr[k] = ((uint32_t)LSA(s) << SHIFT) + (uint32_t)rem;
                s->backwards = 0;
            }
            break;
        }
    }
    if (!SDIR(s)) {
        if (ALFOS(s)) { sample = sample * alfo_step(&s->alfo); sample >>= SHIFT; }
        if (s->eg.state == ATTACK) sample = (sample * eg_update(s)) >> SHIFT;
        else sample = (sample * S.eg_table[eg_update(s) >> (SHIFT - 10)]) >> SHIFT;
    }
    if (!STWINH(s)) {
        uint16_t enc = (uint16_t)((SDIR(s) ? 0 : TL(s)) | (0x7 << 0xd));
        *S.rbufdst = (int16_t)((sample * S.lpan[enc]) >> (SHIFT + 1));
    }
    return sample;
}

void scsp_sample(int16_t *outl, int16_t *outr)
{
    /* timers (MAME fires them from attotime; here they count output samples) */
    for (int t = 0; t < 3; t++)
        if (S.tim_left[t] > 0 && --S.tim_left[t] == 0) timer_fire(t);

    int32_t smpl = 0, smpr = 0;
    for (int sl = 0; sl < 32; ++sl) {
        S.rbufdst = S.ringbuf + S.bufptr;
        Slot *s = &S.slots[sl];
        if (s->active) {
            int32_t sample = update_slot(s);
            uint16_t tl = (uint16_t)(SDIR(s) ? 0 : TL(s));
            uint16_t enc = (uint16_t)(tl | (IMXL(s) << 0xd));
            S.dsp.MIXS[ISEL(s)] += (sample * S.lpan[enc]) >> (SHIFT - 2);
            enc = (uint16_t)(tl | (DIPAN(s) << 0x8) | (DISDL(s) << 0xd));
            smpl += (sample * S.lpan[enc]) >> SHIFT;
            smpr += (sample * S.rpan[enc]) >> SHIFT;
        }
        S.bufptr = (S.bufptr + 1) & 63;
    }
    dsp_step(&S.dsp);
    for (int i = 0; i < 16; ++i) {
        Slot *s = &S.slots[i];
        if (EFSDL(s)) {
            uint16_t enc = (uint16_t)((EFPAN(s) << 0x8) | (EFSDL(s) << 0xd));
            smpl += (S.dsp.EFREG[i] * S.lpan[enc]) >> SHIFT;
            smpr += (S.dsp.EFREG[i] * S.rpan[enc]) >> SHIFT;
        }
    }
    /* EXTS inputs are silent on this board */
    if (S.regs[0] & 0x100) { smpl >>= 2; smpr >>= 2; }   /* 18-bit DAC: scale like MAME's 131072 range to 16 bits */
    else { smpl >>= 2; smpr >>= 2; }
    /* master volume, MAME set_output_gain(MVOL / 15) */
    int mvol = S.regs[0] & 0xf;
    smpl = smpl * mvol / 15;
    smpr = smpr * mvol / 15;
    *outl = (int16_t)(smpl < -32768 ? -32768 : smpl > 32767 ? 32767 : smpl);
    *outr = (int16_t)(smpr < -32768 ? -32768 : smpr > 32767 ? 32767 : smpr);

    /* MSLC monitor latch, updated every sample */
    Slot *m = &S.slots[S.latched_mslc];
    uint32_t sgc = (uint32_t)m->eg.state & 3, ca = (m->cur_addr >> (SHIFT + 12)) & 0xf;
    uint32_t eg = (uint32_t)(0x1f - (m->eg.volume >> (EG_SHIFT + 5))) & 0x1f;
    S.latched_mslc_data = (uint16_t)((ca << 7) | (sgc << 5) | eg);
}

void scsp_init(uint8_t *ram)
{
    memset(&S, 0, sizeof S);
    S.ram = ram;
    S.rng = 12345;
    S.dsp.RBL = 8 * 1024;
    S.dsp.stopped = 1;
    for (int i = 0; i < 0x400; ++i) {
        float envDB = (float)(3 * (i - 0x3ff)) / 32.0f;
        S.eg_table[i] = (int32_t)(powf(10.0f, envDB / 20.0f) * (float)(1 << SHIFT));
    }
    for (int i = 0; i < 0x10000; ++i) {
        int iTL = i & 0xff, iPAN = (i >> 8) & 0x1f, iSDL = (i >> 13) & 7;
        float db = 0.0f, TL, PAN, LPAN, RPAN, fSDL;
        if (iTL & 0x01) db -= 0.4f; if (iTL & 0x02) db -= 0.8f; if (iTL & 0x04) db -= 1.5f; if (iTL & 0x08) db -= 3.0f;
        if (iTL & 0x10) db -= 6.0f; if (iTL & 0x20) db -= 12.0f; if (iTL & 0x40) db -= 24.0f; if (iTL & 0x80) db -= 48.0f;
        TL = powf(10.0f, db / 20.0f);
        db = 0;
        if (iPAN & 1) db -= 3.0f; if (iPAN & 2) db -= 6.0f; if (iPAN & 4) db -= 12.0f; if (iPAN & 8) db -= 24.0f;
        PAN = ((iPAN & 0xf) == 0xf) ? 0.0f : powf(10.0f, db / 20.0f);
        if (iPAN < 0x10) { LPAN = PAN; RPAN = 1.0f; } else { RPAN = PAN; LPAN = 1.0f; }
        fSDL = iSDL ? powf(10.0f, SDLT[iSDL] / 20.0f) : 0.0f;
        S.lpan[i] = (int)FIX(4.0f * LPAN * TL * fSDL);
        S.rpan[i] = (int)FIX(4.0f * RPAN * TL * fSDL);
    }
    for (int i = 2; i < 64; ++i) {
        double t = ARTimes[i];
        S.artable[i] = t != 0.0 ? (int)((1023 * 1000.0) / (44100.0 * t) * (double)(1 << EG_SHIFT)) : 1024 << EG_SHIFT;
        t = DRTimes[i];
        S.drtable[i] = (int)((1023 * 1000.0) / (44100.0 * t) * (double)(1 << EG_SHIFT));
    }
    for (int i = 0; i < 32; ++i) { S.slots[i].active = 0; S.slots[i].eg.state = RELEASE; }
    for (int i = 0; i < 256; ++i) {
        int a, p;
        a = 255 - i; p = i < 128 ? i : i - 256;
        S.alfo_saw[i] = a; S.plfo_saw[i] = p;
        if (i < 128) { a = 255; p = 127; } else { a = 0; p = -128; }
        S.alfo_sqr[i] = a; S.plfo_sqr[i] = p;
        a = i < 128 ? 255 - i * 2 : i * 2 - 256;
        if (i < 64) p = i * 2; else if (i < 128) p = 255 - i * 2; else if (i < 192) p = 256 - i * 2; else p = i * 2 - 511;
        S.alfo_tri[i] = a; S.plfo_tri[i] = p;
        a = (int)(rnd() & 0xff); p = 128 - a;
        S.alfo_noi[i] = a; S.plfo_noi[i] = p;
    }
    for (int s = 0; s < 8; ++s) {
        float limit = PSCALE[s];
        for (int i = -128; i < 128; ++i) S.pscales[s][i + 128] = (int)CENTS((limit * (float)i) / 128.0f);
        limit = -ASCALE[s];
        for (int i = 0; i < 256; ++i) S.ascales[s][i] = (int)DB((limit * (float)i) / 256.0f);
    }
    S.tim_cnt[0] = S.tim_cnt[1] = S.tim_cnt[2] = 0xffff;
    scsp_irq_lines = 0;
}
