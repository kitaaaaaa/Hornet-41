/* Sega Model 1 sound board, as fitted to the Manx TT Deluxe cabinet ("additional sounds - Deluxe version only",
 * MAME model2.cpp manxttdx). Memory map and wiring from MAME's segam1audio.cpp (BSD-3-Clause, R. Belmont):
 *   0x000000-0x03ffff ROM (epr-18742.7)        0xc20000 i8251 UART (byte lane 1), RxRDY -> IRQ 2
 *   0xc40000 MultiPCM 1, 0xc50000 its bank     0xc60000 MultiPCM 2 (no samples on Manx), 0xc70000 its bank
 *   0xd00000 YM3438                            0xf00000-0xf0ffff RAM
 * 68000 at 10 MHz. It hears the same serial bytes as the main sound board (m1_rx, called by the main board as
 * each byte is taken). It runs on its own thread a little ahead of the main board and hands stereo samples over
 * a ring (m1_mix). Mix levels as MAME: MultiPCM 0.5 each, YM3438 0.3, then m1_vol (--m1vol, default 15%: the
 * level against the main sound board is the user's choice). Used by the Motor Raid DX build (M2_DX) for the bike
 * engine, at the user's direction, with Manx TT's board ROMs; mixed while the game is in Deluxe cabinet mode. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "m68k.h"
#include "multipcm.h"

#define M1_CPU_HZ 10000000
#define OUT_RATE 44100
#define RING 1024             /* stereo samples; the thread stays at most ~RING/2 ahead */
#define AHEAD 512

uint32_t ym_init(uint32_t clock);
void ym_write(uint32_t offset, uint8_t data);
uint8_t ym_read(uint32_t offset);
void ym_sample(int32_t *l, int32_t *r);

static M68K cpu;
static uint8_t *rom, *ram, *pcm1, *pcm2;
static MultiPCM mpcm1, mpcm2;
static int64_t next_sample, frac;            /* cycles of the next output sample; remainder in 1/OUT_RATE cycles */
static double ym_rate, ym_pos;               /* YM3438 samples per output sample, and its phase */
static int32_t ym_prev[2], ym_cur[2];
static int m1_running;
int m1_started;
volatile int m1_enable;   /* set by the main board: the game is in Deluxe cabinet mode */

/* serial in: main sound thread -> this thread */
static volatile uint8_t rxq[256];
static volatile LONG rxq_w, rxq_r;
static int rx_full;           /* i8251 receive buffer holds a byte (RxRDY) */
static uint8_t rx_data;
static double m1_vol = 0.15;  /* level against the main sound board (user's choice for Motor Raid DX; --m1vol percent) */
void m1_set_volume(int percent) { m1_vol = percent / 100.0; }

/* output ring: this thread -> main sound thread */
static int16_t ring[RING * 2];
static volatile LONG ring_w, ring_r;

void m1_rx(uint8_t b)
{
    if (!m1_running) return;
    if (((rxq_w + 1) & 255) == (rxq_r & 255)) return;
    rxq[rxq_w & 255] = b;
    MemoryBarrier();
    InterlockedExchange(&rxq_w, (rxq_w + 1) & 255);
}

void m1_mix(int32_t *l, int32_t *r)
{
    if (!m1_running || ring_r == ring_w) { *l = *r = 0; return; }
    *l = ring[(ring_r % RING) * 2];
    *r = ring[(ring_r % RING) * 2 + 1];
    MemoryBarrier();
    InterlockedExchange(&ring_r, (ring_r + 1) % (RING * 4));
}

/* ---------------- 68000 I/O ---------------- */
uint32_t snd_io_read(M68K *c, uint32_t a, int size)
{
    (void)c; (void)size;
    if (a >= 0xc20000 && a < 0xc20004) {
        if ((a & 2) == 0) { rx_full = 0; return rx_data; }               /* data */
        return 0x05 | (rx_full ? 0x02 : 0) | 0x80;                        /* status: TxRDY, TxEMPTY, RxRDY, DSR */
    }
    if (a >= 0xd00000 && a < 0xd00008) return ym_read((a - 0xd00000) >> 1);
    return 0;
}

void snd_io_write(M68K *c, uint32_t a, uint32_t v, int size)
{
    (void)c; (void)size;
    if (a >= 0xc40000 && a < 0xc40008) {
        multipcm_write(&mpcm1, (int)((a - 0xc40000) >> 1), (uint8_t)v); return;
    }
    if (a >= 0xc60000 && a < 0xc60008) { multipcm_write(&mpcm2, (int)((a - 0xc60000) >> 1), (uint8_t)v); return; }
    if (a >= 0xc50000 && a < 0xc50002) { mpcm1.bank = (int)(v & 3); return; }
    if (a >= 0xc70000 && a < 0xc70002) { mpcm2.bank = (int)(v & 3); return; }
    if (a >= 0xd00000 && a < 0xd00008) { ym_write((a - 0xd00000) >> 1, (uint8_t)v); return; }
    /* 0xc20000: UART mode/command and transmit -- nothing listens on this port's output here */
}

static int16_t clamp16(int32_t v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

void snd_scheduler(M68K *c)
{
    while (c->cycles >= next_sample) {
        /* the UART takes the next byte once the program has read the last one */
        if (!rx_full && rxq_r != rxq_w) {
            rx_data = rxq[rxq_r & 255];
            rx_full = 1;
            MemoryBarrier();
            InterlockedExchange(&rxq_r, (rxq_r + 1) & 255);
        }
        int32_t l1, r1, l2, r2;
        multipcm_sample(&mpcm1, &l1, &r1);
        multipcm_sample(&mpcm2, &l2, &r2);
        ym_pos += ym_rate;
        while (ym_pos >= 1.0) { ym_prev[0] = ym_cur[0]; ym_prev[1] = ym_cur[1]; ym_sample(&ym_cur[0], &ym_cur[1]); ym_pos -= 1.0; }
        double yl = ym_prev[0] + (ym_cur[0] - ym_prev[0]) * ym_pos, yr = ym_prev[1] + (ym_cur[1] - ym_prev[1]) * ym_pos;
        int32_t outl = (int32_t)(m1_vol * (0.5 * l1 + 0.5 * l2 + 0.3 * yl)), outr = (int32_t)(m1_vol * (0.5 * r1 + 0.5 * r2 + 0.3 * yr));
        while (m1_running && ((ring_w - ring_r + RING * 4) % (RING * 4)) >= AHEAD) Sleep(0);   /* wait for the main board */
        ring[(ring_w % RING) * 2] = clamp16(outl);
        ring[(ring_w % RING) * 2 + 1] = clamp16(outr);
        MemoryBarrier();
        InterlockedExchange(&ring_w, (ring_w + 1) % (RING * 4));
        frac += M1_CPU_HZ;
        next_sample += frac / OUT_RATE;
        frac %= OUT_RATE;
    }
    c->irq_level = rx_full ? 2 : 0;
    c->next_event = next_sample;
}

/* ---------------- setup ---------------- */
static void map(uint32_t lo, uint32_t size, uint8_t *mem, int writable)
{
    for (uint32_t a = lo; a < lo + size; a += 0x10000) {
        cpu.page[a >> 16] = mem + (a - lo);
        cpu.wpage[a >> 16] = writable ? mem + (a - lo) : NULL;
    }
}

static DWORD WINAPI m1_thread(LPVOID arg) { (void)arg; m68k_run(&cpu); return 0; }

int m1_start(const char *romdir, const char *engine_dir)   /* engine_dir: Motor Raid ROMs, or NULL (Manx TT) */
{
    char p[512];
    rom = calloc(1, 0xc0000);
    ram = calloc(1, 0x10000);
    pcm1 = calloc(1, 0x400000);
    pcm2 = calloc(1, 0x400000);   /* MAME: ROMREGION_ERASE00, no sample ROM on this set */
    snprintf(p, sizeof p, "%s/epr-18742.7", romdir);
    FILE *f = fopen(p, "rb");
    if (!f) { fprintf(stderr, "m1 sound: missing %s\n", p); return 0; }
    size_t n = fread(rom, 1, 0x20000, f);
    fclose(f);
    for (size_t i = 0; i + 1 < n; i += 2) { uint8_t t = rom[i]; rom[i] = rom[i + 1]; rom[i + 1] = t; }   /* ROM_LOAD16_WORD_SWAP */
    snprintf(p, sizeof p, "%s/mpr-18743.32", romdir);
    f = fopen(p, "rb");
    if (!f) { fprintf(stderr, "m1 sound: missing %s\n", p); return 0; }
    fread(pcm1, 1, 0x200000, f);
    fclose(f);
    map(0x000000, 0x40000, rom, 0);
    map(0x080000, 0x20000, rom + 0x20000, 0);
    map(0xf00000, 0x10000, ram, 1);
    multipcm_init(&mpcm1, pcm1, (float)OUT_RATE);
    {   /* Motor Raid's engine through this board (user's choice): its looped engine waveform, as the Twin's sound
         * program streams it (main board sample ROMs at 0x35664A, 0x3FE6 signed 8-bit samples), replaces Manx TT's
         * engine layers 0x40-0x45. Each layer plays it at a rate scale that keeps all layers on one engine pitch
         * (their measured rate ratios on this board, 0.8959 / 0.8986 / 0.8947 / 0.9187 / 0.9249 apart) and puts the
         * top revs (layer 0x44 at 1.4045) at the Twin's top-revs rate for the loop (0.5356). */
        static uint8_t mr_loop[0x3fe6];
        snprintf(p, sizeof p, "%s/mpr-20031.32", engine_dir ? engine_dir : "");
        FILE *g = engine_dir ? fopen(p, "rb") : NULL;
        uint8_t *rom2 = malloc(0x200000);
        if (g && rom2 && fread(rom2, 1, 0x200000, g) == 0x200000) {
            for (uint32_t i = 0; i < sizeof mr_loop; i++) mr_loop[i] = rom2[(0x15664a + i) ^ 1];   /* ROM_LOAD16_WORD_SWAP */
            mpcm1.extra = mr_loop; mpcm1.extra_len = sizeof mr_loop;
            static const float scale[6] = { 0.2524f, 0.2817f, 0.3135f, 0.3503f, 0.3813f, 0.4123f };
            for (int k = 0; k < 6; k++) multipcm_swap_sample(&mpcm1, 0x40 + k, scale[k]);
        } else if (engine_dir) fprintf(stderr, "m1 sound: Motor Raid engine loop not loaded (%s)\n", p);
        if (g) fclose(g);
        free(rom2);
    }
    multipcm_init(&mpcm2, pcm2, (float)OUT_RATE);
    ym_rate = (double)ym_init(8000000) / OUT_RATE;
    m68k_reset(&cpu);
    next_sample = M1_CPU_HZ / OUT_RATE;
    m1_running = 1;
    HANDLE h = CreateThread(NULL, 1 << 20, m1_thread, NULL, 0, NULL);
    if (!h) { m1_running = 0; return 0; }
    CloseHandle(h);
    m1_started = 1;
    return 1;
}
