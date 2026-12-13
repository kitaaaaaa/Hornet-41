/* Sega Model 2A-CRX board for the recompiled Motor Raid: memory map, copro (TGP) FIFOs,
 * interrupts, timers, vblank. Register behaviour follows MAME's model2 driver.
 * Devices not yet written (geometrizer, tilemap, palette, I/O, sound) are RAM-backed stubs
 * that count accesses. */
#include <stdio.h>
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "../cpu/i960.h"
#include "../tgp/tgp.h"
#include "model2.h"
#include "m2io.h"
#include "../snd/sndboard.h"
#ifdef M2_DAYTONA
#include "dpram.h"
#else
#include "manx.h"
#include "../snd/music.h"
#endif

#define CPU_HZ 25000000
#ifdef M2_DAYTONA
#define POLY_ROM_BYTES 0x1000000   /* MAME daytona "polygons" region */
#else
#define POLY_ROM_BYTES 0x2000000
#endif
#define FRAME_CYCLES (CPU_HZ / 16000000.0 * 656 * 424)   /* 16 MHz pixel clock, 656 x 424 */

M2 m2;
int m2_max_detail;   /* no levels of detail (--max-detail, graphics menu) */
float m2_cull_x = 1.0f;   /* widescreen: the game's sideways frustum tests scaled by 4:3 / aspect */
int m2_inf_draw;     /* no draw distance (--max-detail, graphics menu) */
int m2_onboard_rider, m2_hide_head, m2_skip_part, m2_part_n;   /* Manx TT ONBOARD RIDER: patches in tools/i960recomp.py */
int m2_segal_unlocked, m2_segal_done;   /* settings menu SEGAL option; the patch in tools/i960recomp.py */
int m2_alt_color;   /* settings menu BIKE COLOR option (the CPU-colour code); tools/i960recomp.py */

/* ---------------- ROM loading ---------------- */
static uint8_t *load_file(const char *dir, const char *name, size_t want)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb");
    if (!f) { fprintf(stderr, "missing ROM %s\n", p); exit(2); }
    uint8_t *b = malloc(want);
    size_t n = fread(b, 1, want, f);
    fclose(f);
    if (n != want) { fprintf(stderr, "ROM %s: %zu bytes, expected %zu\n", p, n, want); exit(2); }
    return b;
}

/* ROM_LOAD32_WORD pair: 16-bit halves interleaved into 32-bit words */
static void load32_word(uint8_t *dst, const char *dir, const char *even, const char *odd, size_t each)
{
    uint8_t *e = load_file(dir, even, each), *o = load_file(dir, odd, each);
    for (size_t i = 0; i < each; i += 2) {
        memcpy(dst + i * 2, e + i, 2);
        memcpy(dst + i * 2 + 2, o + i, 2);
    }
    free(e); free(o);
}

static void load_roms(const char *dir)
{
    m2.prog = calloc(1, 0x200000);
#ifdef M2_DAYTONA   /* Daytona USA, Revision A (MAME daytona) */
    load32_word(m2.prog, dir, "epr-16722a.12", "epr-16723a.13", 0x20000);
    m2.data = calloc(1, 0x2000000);
    load32_word(m2.data + 0x000000, dir, "mpr-16528.10", "mpr-16529.11", 0x200000);
    load32_word(m2.data + 0x400000, dir, "mpr-16808.8", "mpr-16809.9", 0x200000);
    load32_word(m2.data + 0x800000, dir, "epr-16724a.6", "epr-16725a.7", 0x80000);
    for (int i = 1; i < 8; i++) memcpy(m2.data + 0x800000 + i * 0x100000, m2.data + 0x800000, 0x100000);
    m2.copro_data = calloc(1, 0x800000);
    load32_word(m2.copro_data, dir, "mpr-16537.ic28", "mpr-16536.ic29", 0x200000);
    m2.polygon_rom = calloc(1, 0x2000000);
    load32_word((uint8_t *)m2.polygon_rom + 0x000000, dir, "mpr-16523.ic16", "mpr-16518.ic20", 0x200000);
    load32_word((uint8_t *)m2.polygon_rom + 0x400000, dir, "mpr-16524.ic17", "mpr-16519.ic21", 0x200000);
    load32_word((uint8_t *)m2.polygon_rom + 0x800000, dir, "mpr-16525.ic18", "mpr-16520.ic22", 0x200000);
    load32_word((uint8_t *)m2.polygon_rom + 0xc00000, dir, "mpr-16772.ic19", "mpr-16771.ic23", 0x200000);
    m2.texture_rom = calloc(1, 0x1000000);
    load32_word((uint8_t *)m2.texture_rom + 0x000000, dir, "mpr-16522.25", "mpr-16521.24", 0x200000);
    load32_word((uint8_t *)m2.texture_rom + 0x800000, dir, "mpr-16770.27", "mpr-16769.26", 0x200000);
#elif defined(M2_MANX)   /* Manx TT Superbike DX/Twin, Revision D (MAME manxtt) */
    load32_word(m2.prog + 0x000000, dir, "epr-18822d.12", "epr-18823d.13", 0x20000);
    load32_word(m2.prog + 0x040000, dir, "epr-18824d.14", "epr-18825d.15", 0x20000);
    m2.data = calloc(1, 0x2400000);
    load32_word(m2.data + 0x000000, dir, "mpr-18751.10", "mpr-18752.11", 0x200000);
    load32_word(m2.data + 0x400000, dir, "mpr-18749.8", "mpr-18750.9", 0x200000);
    load32_word(m2.data + 0x800000, dir, "mpr-18747.6", "mpr-18748.7", 0x200000);
    load32_word(m2.data + 0xc00000, dir, "epr-18862.4", "epr-18863.5", 0x80000);
    for (int i = 1; i < 4; i++) memcpy(m2.data + 0xc00000 + i * 0x100000, m2.data + 0xc00000, 0x100000);
    m2.copro_data = calloc(1, 0x800000);
    load32_word(m2.copro_data, dir, "mpr-18761.28", "mpr-18762.29", 0x200000);
    m2.polygon_rom = calloc(1, 0x2000000);
    load32_word((uint8_t *)m2.polygon_rom + 0x000000, dir, "mpr-18753.16", "mpr-18756.20", 0x200000);
    load32_word((uint8_t *)m2.polygon_rom + 0x400000, dir, "mpr-18754.17", "mpr-18757.21", 0x200000);
    load32_word((uint8_t *)m2.polygon_rom + 0x800000, dir, "mpr-18755.18", "mpr-18758.22", 0x200000);
    m2.texture_rom = calloc(1, 0x1000000);
    load32_word((uint8_t *)m2.texture_rom, dir, "mpr-18760.25", "mpr-18759.24", 0x200000);
#else
#ifdef M2_DX   /* Motor Raid DX (MAME motoraiddx): its own program and data ROMs, the rest shared */
    load32_word(m2.prog, dir, "epr-20213.12", "epr-20214.13", 0x80000);
#else
    load32_word(m2.prog, dir, "epr-20007.12", "epr-20008.13", 0x80000);
#endif
    m2.data = calloc(1, 0x2400000);
    load32_word(m2.data + 0x0000000, dir, "mpr-20019.10", "mpr-20020.11", 0x400000);
    load32_word(m2.data + 0x0800000, dir, "mpr-20017.8", "mpr-20018.9", 0x400000);
    load32_word(m2.data + 0x1000000, dir, "mpr-20015.6", "mpr-20016.7", 0x400000);
#ifdef M2_DX
    load32_word(m2.data + 0x1800000, dir, "epr-20215.4", "epr-20216.5", 0x80000);
#else
    load32_word(m2.data + 0x1800000, dir, "epr-20013.4", "epr-20014.5", 0x80000);
#endif
    for (int i = 1; i < 8; i++) memcpy(m2.data + 0x1800000 + i * 0x100000, m2.data + 0x1800000, 0x100000);
    m2.copro_data = calloc(1, 0x800000);
    load32_word(m2.copro_data, dir, "epr-20011.28", "epr-20012.29", 0x100000);
    m2.polygon_rom = calloc(1, 0x2000000);
    load32_word((uint8_t *)m2.polygon_rom + 0x0000000, dir, "mpr-20023.16", "mpr-20026.20", 0x400000);
    load32_word((uint8_t *)m2.polygon_rom + 0x0800000, dir, "mpr-20024.17", "mpr-20027.21", 0x400000);
    load32_word((uint8_t *)m2.polygon_rom + 0x1000000, dir, "mpr-20025.18", "mpr-20028.22", 0x400000);
    m2.texture_rom = calloc(1, 0x1000000);
    load32_word((uint8_t *)m2.texture_rom, dir, "mpr-20022.25", "mpr-20021.24", 0x400000);
#endif
    m2.tgp_tables = calloc(1, 0x40000);
    load32_word(m2.tgp_tables, dir, "opr-14742a.45", "opr-14743a.46", 0x20000);
}

/* ---------------- memory map ---------------- */
static void map_direct(uint32_t lo, uint32_t size, uint8_t *mem, uint32_t memsize, int writable)
{
    for (uint32_t a = lo; a < lo + size; a += 0x10000) {
        uint8_t *p = mem + ((a - lo) % memsize);
        m2.cpu.rpage[a >> 16] = p;
        m2.cpu.wpage[a >> 16] = writable ? p : NULL;
    }
}

/* RAM-backed stub storage for unimplemented devices, one 64 KB page each, allocated on use */
static uint8_t *stub_page(uint32_t a)
{
    uint32_t pg = a >> 16;
    if (!m2.stub[pg]) m2.stub[pg] = calloc(1, 0x10000);
    return m2.stub[pg];
}

static void stub_count(uint32_t a, int write)
{
    uint32_t pg = a >> 16;
    if (write) m2.stub_writes[pg]++; else m2.stub_reads[pg]++;
}

/* ---------------- TGP (copro) ---------------- */
int tgp_trace;   /* lines of FIFO traffic still to print (set by the host) */
static uint32_t fin[1 << 16], fout[1 << 16];
static uint32_t fin_r, fin_w, fout_r, fout_w;
#define FIFO_N(r, w) ((w) - (r))

bool tgp_fifo_in_pop(TGP *s, uint32_t *v)
{
    (void)s;
    if (fin_r == fin_w) return false;
    *v = fin[fin_r++ & 0xffff];
    return true;
}
uint32_t tgp_rf_read(TGP *s, unsigned i) { (void)s; (void)i; return 0; }
static uint32_t table(uint32_t i) { uint32_t v; memcpy(&v, m2.tgp_tables + 4 * (i & 0xffff), 4); return v; }
static void tgp_dump(TGP *s)   /* debug: TGP pointers and non-zero data RAM */
{
    fprintf(stderr, "  x0 %04x b0 %04x x1 %04x b1 %04x i0 %04x i1 %04x ram[7] %08x bank %08x\n",
            s->x0, s->b0, s->x1, s->b1, s->i0, s->i1, s->ram[7], m2.tgp_bank);
    for (int r = 0; r < 0x400; r += 8) {
        int nz = 0;
        for (int k = 0; k < 8; k++) nz |= s->ram[r + k] != 0;
        if (!nz) continue;
        fprintf(stderr, "  ram %03x:", r);
        for (int k = 0; k < 8; k++) fprintf(stderr, " %08x", s->ram[r + k]);
        fprintf(stderr, "\n");
    }
    fprintf(stderr, "  table[0..3] %08x %08x %08x %08x, table[0x1000] %08x\n", table(0), table(1), table(2), table(3), table(0x1000));
}
void tgp_rf_write(TGP *s, unsigned i, uint32_t v)
{
    if (i == 2) { fout[fout_w++ & 0xffff] = v; m2.tgp_out++; if (v) m2.tgp_out_nz++;
        if (tgp_trace > 0) { static int dumped; tgp_trace--; fprintf(stderr, "tgp out %08x  (%g)\n", v, (double)*(float *)&v); if (!dumped++) tgp_dump(s); } }
    else if (i == 3) { m2.tgp_bank = v; m2.tgp_last_bank = v; }
}
uint32_t tgp_io_read(TGP *s, uint16_t ea)
{
    (void)s;
    if (m2.tgp_bank & 0xc00000) {
        uint32_t adr = (m2.tgp_bank & 0xff0000) | ea, v = 0;
        m2.tgp_bankr++;
        if (adr & 0x800000) memcpy(&v, m2.copro_data + 4 * (adr & 0x1fffff), 4);
        else if (adr & 0x400000) memcpy(&v, m2.bufferram + 4 * (adr & 0x7fff), 4);
        return v;
    }
    if (ea == 0x20 || ea == 0x21) {   /* sin/cos */
        uint32_t ang = m2.sincos_base + (ea - 0x20) * 0x4000, idx = ang & 0x3fff;
        if (ang & 0x4000) idx = (0x4000 - idx) < 0x3fff ? 0x4000 - idx : 0x3fff;
        uint32_t r = table(idx);
        return (ang & 0x8000) ? r ^ 0x80000000u : r;
    }
    if (ea >= 0x24 && ea <= 0x27) {   /* atan */
        uint8_t ie = (uint8_t)(0x88 - (m2.atan_base[3] >> 23));
        int s0 = !!(m2.atan_base[0] & 0x80000000u), s1 = !!(m2.atan_base[1] & 0x80000000u);
        int s2 = (m2.atan_base[0] & 0x7fffffffu) <= (m2.atan_base[1] & 0x7fffffffu);
        uint32_t im = m2.atan_base[3] & 0x7fffff;
        uint32_t idx = ie <= 0x17 ? (im | 0x800000) >> ie : 0;
        if (idx == 0x4000) idx = 0x3fff;
        uint32_t r = table(idx | 0x4000);
        if (s0 ^ s1 ^ s2) r >>= 16;
        if (s2) r += 0x4000;
        if ((s0 && !s2) || (s1 && s2)) r += 0x8000;
        return r & 0xffff;
    }
    if (ea == 0x28 || ea == 0x29) {   /* 1/x */
        uint32_t idx = ((m2.inv_base >> 9) & 0x3ffe) | (ea & 1);
        uint32_t r = table(idx | 0x8000);
        uint8_t bexp = (m2.inv_base >> 23) & 0xff;
        uint8_t ex = (uint8_t)((r >> 23) + (0x7f - bexp));
        r = (r & 0x007fffff) | ((uint32_t)ex << 23);
        if ((m2.inv_base & 0x80000000u) && (ea & 1)) r |= 0x80000000u;
        return r;
    }
    if (ea == 0x2a || ea == 0x2b) {   /* 1/sqrt(x) */
        uint32_t idx = 0x2000 ^ (((m2.isqrt_base >> 10) & 0x3ffe) | (ea & 1));
        uint32_t r = table(idx | 0xc000);
        uint8_t bexp = (m2.isqrt_base >> 24) & 0x7f;
        uint8_t ex = (uint8_t)((r >> 23) + (0x3f - bexp));
        r = (r & 0x807fffff) | ((uint32_t)ex << 23);
        if (!(ea & 1)) r &= 0x7fffffffu;
        return r;
    }
    return 0;
}
void tgp_io_write(TGP *s, uint16_t ea, uint32_t v)
{
    if (m2.tgp_bank & 0xc00000) {
        uint32_t adr = (m2.tgp_bank & 0xff0000) | ea;
        if (adr & 0x400000) { memcpy(m2.bufferram + 4 * (adr & 0x7fff), &v, 4); m2.tgp_bankw++; }
        return;
    }
    if (ea == 0x20 || ea == 0x21) m2.sincos_base = v;
    else if (ea >= 0x24 && ea <= 0x27) {
        m2.atan_base[ea - 0x24] = v;
        s->gpio[0] = (m2.atan_base[0] & 0x7fffffffu) <= (m2.atan_base[1] & 0x7fffffffu);
    } else if (ea == 0x28 || ea == 0x29) m2.inv_base = v;
    else if (ea == 0x2a || ea == 0x2b) m2.isqrt_base = v;
}
void tgp_log_badreg(TGP *s, int w, unsigned r, uint16_t pc)
{
    (void)s;
    if (m2.tgp_badreg++ < 20) fprintf(stderr, "tgp: unimplemented reg %s %02x at %03x\n", w ? "write" : "read", r, pc);
}

static void tgp_push(uint32_t v)
{
    m2.tgp_in++;
    if (tgp_trace > 0) { tgp_trace--; fprintf(stderr, "tgp in  %08x  (%g)\n", v, (double)*(float *)&v); }
    fin[fin_w++ & 0xffff] = v;
    /* the TGP runs alongside the i960: give it each input at once. Daytona polls the TGP's results in buffer RAM
       (0x91fff0, prog 0x11c74), which no FIFO read would catch up; waiting for the next scheduler event there made
       each race frame take ~7 vblanks */
    if (m2.tgp_running) tgp_run(&m2.tgp, 1 << 30);
    else if (FIFO_N(fin_r, fin_w) > 0x8000) tgp_run(&m2.tgp, 1 << 30);
}

static void tgp_catch_up(void)
{
    if (m2.tgp_running) tgp_run(&m2.tgp, 1 << 30);   /* runs until it waits for input */
}

static uint32_t copro_fifo_read(void)
{
    if (fout_r == fout_w) tgp_catch_up();
    if (fout_r == fout_w) {
        if (m2.fifo_starve++ < 10) fprintf(stderr, "copro: i960 read an empty output FIFO (ip %08x)\n", m2.cpu.ip);
        return 0;
    }
    return fout[fout_r++ & 0xffff];
}

static void copro_ctl1_write(uint32_t v)
{
    if ((v ^ m2.coproctl) == 0x80000000u) {
        if (v & 0x80000000u) { m2.coprocnt = 0; m2.tgp_running = 0; }
        else {
            fprintf(stderr, "copro: booting TGP with %u words\n", m2.coprocnt);
            tgp_reset(&m2.tgp);
            fin_r = fin_w = fout_r = fout_w = 0;
            m2.tgp_running = 1;
            tgp_catch_up();
        }
    }
    m2.coproctl = v;
}

/* ---------------- interrupts / timers ---------------- */
static void irq_update(void)
{
    i960_set_irq_line(&m2.cpu, 0, (m2.intreq & 0x001) != 0);
    i960_set_irq_line(&m2.cpu, 1, (m2.intreq & 0x002) != 0);
    i960_set_irq_line(&m2.cpu, 2, (m2.intreq & 0x3fc) != 0);
    i960_set_irq_line(&m2.cpu, 3, (m2.intreq & 0xc00) != 0);
}

static uint32_t timer_read(int i)
{
    if (m2.timerrun[i]) {
        int64_t el = m2.cpu.cycles - m2.timerstart[i];
        m2.timervals[i] = m2.timerorig[i] - (uint32_t)el;
    }
    return m2.timervals[i];
}

static void timer_write(int i, uint32_t v)
{
    m2.timervals[i] = m2.timerorig[i] = v;
    m2.timerstart[i] = m2.cpu.cycles;
    m2.timerrun[i] = 1;
    m2.cpu.next_event = 0;
}

static void uart_pins(void);
static int64_t uart_due(void);

void m2_scheduler(I960 *c)
{
    int64_t now = c->cycles, next = (int64_t)m2.next_vblank;
    tgp_catch_up();   /* the TGP runs alongside the i960; keep it up to date with what was sent */
    uart_pins();
    { extern volatile double snd_main_seconds, snd_seconds; extern int snd_headless; extern int snd_started;
      snd_main_seconds = (double)c->cycles / CPU_HZ;
#if !defined(M2_MANX) && !defined(M2_DAYTONA)
      music_time(snd_main_seconds);
#endif
      /* headless test: keep both boards in lockstep so recordings line up with the game */
      if (snd_started && snd_headless) while (snd_seconds < snd_main_seconds - 0.03) Sleep(0); }
    for (int i = 0; i < 4; i++) {
        if (!m2.timerrun[i]) continue;
        int64_t due = m2.timerstart[i] + (int64_t)m2.timerorig[i];
        if (now >= due) {
            m2.timerrun[i] = 0;
            m2.timervals[i] = 0xfffff;
            uint32_t line = 1u << (i + 2);
            if (m2.intena & line) { m2.intreq |= line; irq_update(); }
        } else if (due < next) next = due;
    }
    if (now >= (int64_t)m2.next_vblank) {
        m2.frame++;
        {   /* M2_TGPCOS=<frame>: at that frame run TGP function 0x21 (env-map rotation) for every 16-bit angle,
             * write tgpcos.bin (per angle x', y', z' for (16384,0,0), (0,0,16384), one bike normal), restore the TGP.
             * tools/m2chars.py --tgpcos and tools/m2selblend.py use it (docs/model-format.md section 10). */
            static int fr = -2; if (fr == -2) { const char *e = getenv("M2_TGPCOS"); fr = e ? atoi(e) : -1; }
            if (fr >= 0 && (int)m2.frame == fr) {
                static uint32_t sfin[0x10000], sfout[0x10000]; static TGP st;
                tgp_catch_up();
                memcpy(sfin, fin, sizeof fin); memcpy(sfout, fout, sizeof fout); st = m2.tgp;
                uint32_t r0 = fin_r, w0 = fin_w, r1 = fout_r, w1 = fout_w;
                const float vec[3][3] = { { 16384.0f, 0, 0 }, { 0, 0, 16384.0f }, { -14983.8232f, 4845.8955f, 4520.6733f } };
                FILE *o = fopen("tgpcos.bin", "wb");
                for (uint32_t a = 0; a < 0x10000; a++) {
                    tgp_push((0x2121u & 0x800fffffu) | (0x21u << 23));
                    tgp_push(0x0a801515); tgp_push(a); tgp_push(0x0a001414); tgp_push(0); tgp_push(0x0b001616); tgp_push(0);
                    for (int k = 0; k < 3; k++) {
                        uint32_t w[3]; memcpy(w, vec[k], 12);
                        tgp_push(0x0d001a1a); tgp_push(w[0]); tgp_push(w[1]); tgp_push(w[2]);
                        uint32_t r[3] = { copro_fifo_read(), copro_fifo_read(), copro_fifo_read() };
                        fwrite(r, 4, 3, o);
                    }
                }
                fclose(o);
                memcpy(fin, sfin, sizeof fin); memcpy(fout, sfout, sizeof fout); m2.tgp = st;
                fin_r = r0; fin_w = w0; fout_r = r1; fout_w = w1;
                fprintf(stderr, "tgpcos: wrote tgpcos.bin\n");
            }
        }
        m2.next_vblank += FRAME_CYCLES;
        /* 60 Hz mode or even frame: the geometrizer starts a new frame (MAME screen_vblank -> geo_parse) */
        if ((m2.videocontrol & 1) == 0 || (m2.frame & 1) == 0) {
            tgp_catch_up();
            M2GeoSources src = { (const uint32_t *)m2.bufferram, m2.geo_read_start, m2.polygon_rom, POLY_ROM_BYTES / 4 - 1,
                                 m2.texture_rom, 0x1000000 / 2 - 1, m2.xlat_page[0xc000] };
            { static long long at = -2; if (at == -2) { const char *e = getenv("M2_OBJLOG"); at = e ? atoll(e) : -1; }
              m2geo_log_objects = at >= 0 && m2.frame == (uint64_t)at; }   /* diagnostic */
            /* model export: M2_EXPORT=frame writes work/export/ (objects.txt and the memories tools/daytona_export.py reads) */
            static long long ex_at = -2;
            if (ex_at == -2) { const char *e = getenv("M2_EXPORT"); ex_at = e ? atoll(e) : -1; }
            if (ex_at >= 0 && m2.frame >= (uint64_t)ex_at && !m2geo_export) {
                ex_at = -1;
                CreateDirectoryA("work\\export", NULL);
                m2geo_export = fopen("work/export/objects.txt", "w");
            }
            m2geo_parse(&src, &m2.geo_frame);
            m2geo_log_objects = 0;
            if (m2geo_export) {
                fclose(m2geo_export);
                m2geo_export = NULL;
                struct { const char *n; const void *p; size_t len; } d[] = {
                    { "poly.bin", m2.polygon_rom, POLY_ROM_BYTES }, { "tex.bin", m2.texture_rom, 0x1000000 },
                    { "geotex.bin", m2geo_texture_ram(), 0x20000 }, { "pram0.bin", m2geo_pram(0), 0x20000 }, { "pram1.bin", m2geo_pram(1), 0x20000 }, { "texram0.bin", m2.texram0, 0x200000 },
                    { "texram1.bin", m2.texram1, 0x200000 }, { "luma.bin", m2.lumaram, 0x8000 },
                    { "pal.bin", m2.pal_page, 0x4000 }, { "xlat.bin", m2.xlat_page, 0xc000 } };
                for (size_t k = 0; k < sizeof d / sizeof d[0]; k++) {
                    char path[64];
                    snprintf(path, sizeof path, "work/export/%s", d[k].n);
                    FILE *o = fopen(path, "wb");
                    if (o) { fwrite(d[k].p, 1, d[k].len, o); fclose(o); }
                }
                fprintf(stderr, "model export: frame %llu written to work/export\n", (unsigned long long)m2.frame);
            }
            m2.geo_frames++;
        }
        if (m2.intena & 1) { m2.intreq |= 1; irq_update(); }
        if (m2.on_frame) m2.on_frame();
        next = (int64_t)m2.next_vblank;
        for (int i = 0; i < 4; i++)
            if (m2.timerrun[i] && m2.timerstart[i] + (int64_t)m2.timerorig[i] < next)
                next = m2.timerstart[i] + (int64_t)m2.timerorig[i];
    }
    {   /* the sound UART: run again when its holding register frees, so TxRDY's rise raises IRQ 10 on time */
        int64_t u = uart_due();
        if (u > now && u < next) next = u;
    }
    c->next_event = next;
}

/* ---------------- link board (M2COMM), as MAME without its network simulation ----------------
 * 0x1a00000-0x1a03fff shared RAM, 0x1a04000 CN (enable), 0x1a04002 FG (flag); mirror 0x10000 */
static uint8_t comm_shared[0x4000];
static uint8_t comm_cn, comm_fg, comm_zfg;

static int comm_byte_read(uint32_t a, uint8_t *v)
{
    uint32_t o = a & 0xffff;
    if (o < 0x4000) { *v = comm_shared[o]; return 1; }
    if (o == 0x4000) { *v = (uint8_t)(comm_cn | 0xfe); return 1; }
    if (o == 0x4002) { *v = (uint8_t)(comm_fg | (uint8_t)(~comm_zfg << 7) | 0x7e); return 1; }
    *v = 0;
    return 0;
}

static void comm_byte_write(uint32_t a, uint8_t v)
{
    uint32_t o = a & 0xffff;
    if (o < 0x4000) comm_shared[o] = v;
    else if (o == 0x4000) { comm_cn = v & 1; if (!comm_cn) comm_zfg = comm_cn = comm_fg = 0; }
    else if (o == 0x4002) comm_fg = v & 1;
}

/* ---------------- geometrizer FIFO (MAME geo_w / geo_prg_w / geo_ctl1_w) ---------------- */
uint32_t geo_chain[0x8000][4];   /* capture: return addresses of the routines that wrote each list word */
static void push_geo(uint32_t v)
{
    {   /* capture */
        uint32_t *ch = geo_chain[(m2.geo_write_start / 4) & 0x7fff], fp = m2.cpu.r[0] & ~0x3fu;
        for (int i = 0; i < 4; i++) { ch[i] = fp ? rd32(&m2.cpu, fp + 8) : 0; fp = fp ? rd32(&m2.cpu, fp) & ~0x3fu : 0; }
    }
    ((uint32_t *)m2.bufferram)[(m2.geo_write_start / 4) & 0x7fff] = v;
    m2.geo_write_start += 4;
}

static void geo_reg_write(uint32_t address, uint32_t data)
{
    if (address < 0x1000) {
        if (data & 0x80000000u) {
            push_geo((data & 0x800fffffu) | (((address >> 4) & 0x3f) << 23));
        } else if ((address & 0xf) == 0) {
            uint32_t r = (data & 0x000fffffu) | (((address >> 4) & 0x3f) << 23);
            if (((address >> 4) & 0xc0) && ((address >> 4) & 0x3f) == 1)
                r |= ((address >> 10) & 3) << 29;   /* eye mode */
            push_geo(r);
        }
    } else if (address == 0x1008) m2.geo_write_start = data & 0xfffff;
    else if (address == 0x3008) m2.geo_read_start = data & 0xfffff;
    else if (m2.geo_badreg++ < 10) fprintf(stderr, "geo: write %08x = %08x\n", 0x800000 + address, data);
}

/* ---------------- sound UART (uPD71051 / i8251), as MAME's i8251_device ----------------
 * 0x1c80000 data, 0x1c80002 status (read) / mode-command (write); the other side is the sound board. */
static struct { int next_mode; uint8_t mode, cmd, rx_data; int rx_full, txrdy_pin, rxrdy_pin;
                int hold_full; uint8_t hold; int64_t shift_until; } U = { 1 };
/* one character on the line: 10 bits at 31250 baud (mode 0x4e: x16 of the 500 kHz UART clock) */
#define UART_CHAR_CYCLES (CPU_HZ * 10 / 31250)

/* transmitter, timed on the main board's clock as the 8251 is: a one-byte holding register feeds
 * the shift register, which needs UART_CHAR_CYCLES per character; finished characters go to the
 * sound board's input queue. */
static void uart_tx_step(void)
{
    int64_t now = m2.cpu.cycles;
    if (U.hold_full && now >= U.shift_until) {
#if defined(M2_MANX) || defined(M2_DAYTONA)
        snd_send_byte(U.hold);
#else
        music_byte(U.hold);   /* to Motor Raid's sound board, songs to the music board when that is on */
#endif
        U.hold_full = 0;
        U.shift_until = (U.shift_until > now ? U.shift_until : now) + UART_CHAR_CYCLES;
    }
}

static void uart_fetch(void)
{
    if (!U.rx_full) { int b = snd_recv_byte(); if (b >= 0) { U.rx_data = (uint8_t)b; U.rx_full = 1; } }
}
uint32_t uart_busy_reads, uart_bytes_sent;
/* when a byte waits in the holding register: the cycle the shift register takes it (0 = nothing waiting) */
static int64_t uart_due(void) { return U.hold_full ? U.shift_until : 0; }
static int uart_txrdy(void) { uart_tx_step(); return !U.hold_full; }
static uint8_t uart_status(void)
{
    uart_fetch();
    int txr = uart_txrdy();
    return (uint8_t)((txr ? 1 : 0) | (U.rx_full ? 2 : 0) | ((txr && m2.cpu.cycles >= U.shift_until) ? 4 : 0));
}
/* MAME sound_ready_w: on any change of the TxRDY / RxRDY pins, raise irq bit 10 if one is set */
static void uart_pins(void)
{
    uart_fetch();
    int tx = (U.cmd & 1) && uart_txrdy(), rx = (U.cmd & 4) && U.rx_full;
    if (tx != U.txrdy_pin || rx != U.rxrdy_pin) {
        U.txrdy_pin = tx; U.rxrdy_pin = rx;
        if ((tx || rx) && (m2.intena & 0x400)) { m2.intreq |= 0x400; irq_update(); }
    }
}
static uint8_t uart_read(int reg)
{
    if (reg) { uint8_t st = uart_status(); if (!(st & 1)) uart_busy_reads++; return st; }
    uart_fetch();
    uint8_t v = U.rx_data;
    U.rx_full = 0;
    uart_pins();
    return v;
}
static void uart_write(int reg, uint8_t v)
{
    if (!reg) {
        uart_tx_step();
        U.hold = v; U.hold_full = 1; uart_bytes_sent++;
        /* the 8251 drops TxRDY when the CPU writes a character and raises it again when the character moves
         * to the shift register; the rise is what interrupts the game's sender (0x19F98, one byte per IRQ 10).
         * Before this, TxRDY was only looked at here, after the move, so it never seemed to fall: no interrupt,
         * the game's 16-command sound queue (0x503001) filled and dropped commands, such as the skid's stop. */
        U.txrdy_pin = 0;
        uart_tx_step();
        uart_pins();
        if (U.hold_full && (int64_t)m2.cpu.next_event > U.shift_until) m2.cpu.next_event = U.shift_until;
        return;
    }
    if (U.next_mode) { U.mode = v; U.next_mode = 0; fprintf(stderr, "uart: mode byte %02x\n", v); return; }
    if (v & 0x40) { U.next_mode = 1; v = 0x40; }
    U.cmd = v;
    uart_pins();
}

/* ---------------- MMIO ---------------- */
int m2_mmio_burst(I960 *c, uint32_t a)
{
    (void)c;
    /* MAME's BURST flag: these device ranges step; registers and FIFOs see one address */
    return (a >= 0x804000 && a < 0x808000) || (a >= 0x880000 && a < 0x884000) || (a >= 0x12000000 && a < 0x12820000);
}

uint32_t m2_mmio_read(I960 *c, uint32_t a, int size)
{
    (void)c;
    if (a >= 0x884000 && a < 0x888000) return copro_fifo_read();
#ifdef M2_MANX
    /* Manx TT's other drive board path (0x1C00022, used only when 0x1C00202 echoes 0x4D: not on this I/O board):
     * MAME model2a_crx_mem maps only 0x1C00000-0x1C0001F */
    if (a >= 0x1c00020 && a < 0x1c10000) return 0;
#endif
    if (a >= 0x10000000 && a < 0x10200000)   /* MAME render_mode_r */
        return (((m2.render_mode >> 14) & 1) << 14) | (((m2.render_mode >> 2) & 1) << 2) | (m2.render_mode & 1);
    if (a >= 0x800000 && a < 0x804000) {
        uint32_t ad = a - 0x800000;
        return ad == 0x2008 ? m2.geo_write_start : ad == 0x3008 ? m2.geo_read_start : 0;
    }
    if (a >= 0x12000000 && a < 0x12800000) {   /* texture RAM, read as plain RAM like MAME's share */
        uint32_t *t = (a & 0x400000) ? m2.texram1 : m2.texram0;
        return t[((a & 0x1fffff) >> 2) & 0x7ffff];
    }
    if (a >= 0x12800000 && a < 0x12820000) return m2.lumaram[((a - 0x12800000) >> 2) & 0x7fff];
    switch (a) {
    case 0x980000: return m2.coproctl;
    case 0x980004: if (fout_r == fout_w) tgp_catch_up(); return fout_r == fout_w ? 1 : 0;
    case 0x98000c: {   /* MAME videoctl_r: the frame bit follows the render mode (60 Hz: every frame) */
        uint32_t fn = (m2.render_mode & 4) ? (((uint32_t)m2.frame & 1) << 2) : (((uint32_t)m2.frame & 2) << 1);
        return fn | (m2.videocontrol & 3);
    }
    case 0xe80000: return m2.intreq;
    case 0xe80004: return m2.intena;
    case 0xf00000: case 0xf00004: case 0xf00008: case 0xf0000c: return timer_read((a >> 2) & 3);
    }
    if (a >= 0x1c80000 && a < 0x1c80004) {   /* UART: data at byte 0, status at byte 2 */
        uint32_t v = 0;
        for (int i = 0; i < size; i++) { uint32_t b = a + (uint32_t)i; if (!(b & 1)) v |= (uint32_t)uart_read((int)((b >> 1) & 1)) << (8 * i); }
        return v;
    }
#ifdef M2_DAYTONA
    if (a >= 0x1c00000 && a < 0x1c01000) {   /* Model 1 I/O board dual-port RAM (MAME: umask 0x00ff00ff) */
        uint32_t v = 0;
        for (int i = 0; i < size; i++) { uint32_t b = a + (uint32_t)i; if (!(b & 1)) v |= (uint32_t)dpram_read((b - 0x1c00000) >> 1) << (8 * i); }
        return v;
    }
#endif
    if (a >= 0x1c00000 && a < 0x1c00020) {   /* 315-5649: register n at byte (n/2)*4 + (n&1)*2 */
        uint32_t v = 0;
        for (int i = 0; i < size; i++) {
            uint32_t b = a + (uint32_t)i, lane = b & 3;
            if (lane == 0 || lane == 2) {
                int reg = (int)(((b - 0x1c00000) >> 2) * 2 + (lane >> 1));
#if defined(M2_MANX) && defined(M2_DX)   /* register 3: the drive board's reply (src/board/cabinet.c) */
                extern uint8_t cabinet_reply(uint8_t centre_byte);
                if (reg == 3) { v |= (uint32_t)cabinet_reply(rd8(&m2.cpu, 0x5bba12)) << (8 * i); continue; }
#elif defined(M2_DX)   /* register 3: the drive board's reply (src/board/drive.c) */
                extern uint8_t drive_reply(void);
                if (reg == 3) { v |= (uint32_t)drive_reply() << (8 * i); continue; }
#endif
                v |= (uint32_t)m2io_read(reg) << (8 * i);
            }
        }
        return v;
    }
    if ((a & ~0x1ffffu) == 0x1a00000) {
        uint32_t v = 0;
        for (int i = 0; i < size; i++) { uint8_t b; comm_byte_read(a + (uint32_t)i, &b); v |= (uint32_t)b << (8 * i); }
        m2.comm_reads++;
        return v;
    }
    stub_count(a, 0);
    uint8_t *p = stub_page(a);
    uint32_t v = 0;
    memcpy(&v, p + (a & 0xffff), (size_t)size);
    return v;
}

void m2_mmio_write(I960 *c, uint32_t a, uint32_t v, int size)
{
    (void)c;
    if (a >= 0x12000000 && a < 0x12820000 && getenv("M2_TEXLOG")) {   /* diagnostic: texture/luma writers */
        static uint32_t last_ip, last_a, run; static int lines;
        if (c->ip != last_ip || a != last_a + 4) {
            if (run && lines < 4000) { lines++; fprintf(stderr, "texwrite: ip %08x, %u writes ending %08x (frame %llu)\n", last_ip, run, last_a, (unsigned long long)m2.frame); }
            run = 0;
        }
        last_ip = c->ip; last_a = a; run++;
    }
    if ((a >= 0x1000000 && a < 0x1020000) || (a >= 0x1100000 && a < 0x1120000)) {   /* tile RAM (and its mirrors) */
        uint32_t off = a & 0xffff;
        memcpy(m2.tile_ram + off, &v, (size_t)size);
        if (off < 0x8000) {   /* tile names: note the writer (the return address in the current frame) */
            uint32_t fp = m2.cpu.r[0] & ~0x3fu, w = fp ? rd32(&m2.cpu, fp + 8) : 0;
            for (uint32_t b = off >> 1; b <= ((off + (uint32_t)size - 1) >> 1) && b < 0x4000; b++) m2.tile_writer[b] = w;
        }
        return;
    }
    if (a >= 0x884000 && a < 0x888000) {
        if (m2.coproctl & 0x80000000u) { if (m2.coprocnt < TGP_PROG_WORDS) m2.tgp.prog[m2.coprocnt] = v; m2.coprocnt++; }
        else tgp_push(v);
        return;
    }
    if (a >= 0x10000000 && a < 0x10200000) { m2.render_mode = v & 0x4005; return; }
    if (a >= 0x800000 && a < 0x804000) { geo_reg_write(a - 0x800000, v); return; }
    if (a >= 0x804000 && a < 0x808000) { if (m2.geoctl & 0x80000000u) m2.geocnt++; else push_geo(v); return; }
    if (a >= 0x12000000 && a < 0x12800000) {   /* tex0_w / tex1_w: each word write fills one 16-bit half */
        uint32_t *t = (a & 0x400000) ? m2.texram1 : m2.texram0;
        uint32_t off = (a & 0x1fffff) >> 2, i = (off >> 1) & 0x7ffff;
        if (off & 1) t[i] = (t[i] & 0x0000ffffu) | ((v & 0xffff) << 16);
        else t[i] = (t[i] & 0xffff0000u) | (v & 0xffff);
        return;
    }
    if (a >= 0x12800000 && a < 0x12820000) {
        m2.lumaram[((a - 0x12800000) >> 2) & 0x7fff] = (uint8_t)v; return;
    }
    if (a >= 0x880000 && a < 0x884000) {   /* copro function port */
        tgp_push((v & 0x800fffffu) | ((((a - 0x880000) >> 4) & 0xff) << 23));
        return;
    }
    switch (a) {
    case 0x980000: copro_ctl1_write(v); return;
    case 0x98000c: m2.videocontrol = v; return;
    case 0x980008: if ((v ^ m2.geoctl) == 0x80000000u && (v & 0x80000000u)) m2.geocnt = 0; m2.geoctl = v; return;
    case 0xe80000: m2.intreq &= v; irq_update(); return;
    case 0xe80004: m2.intena = v; if ((v & 0x400) && (U.txrdy_pin || U.rxrdy_pin)) { m2.intreq |= 0x400; irq_update(); } return;
    case 0xf00000: case 0xf00004: case 0xf00008: case 0xf0000c: timer_write((a >> 2) & 3, v); return;
    }
    if (a < 0x200000) return;   /* ROM */
#ifdef M2_DAYTONA
    if (a >= 0x220000 && a < 0x240000) return;   /* ROM (MAME model2o_mem) */
#endif
#ifdef M2_MANX
    if (a >= 0x1c00020 && a < 0x1c10000) return;   /* MAME model2a_crx_mem: unmapped */
#endif
    if (a >= 0x1c80000 && a < 0x1c80004) {
        for (int i = 0; i < size; i++) { uint32_t b = a + (uint32_t)i; if (!(b & 1)) uart_write((int)((b >> 1) & 1), (uint8_t)(v >> (8 * i))); }
        return;
    }
#ifdef M2_DAYTONA
    if (a >= 0x1c00000 && a < 0x1c01000) {
        for (int i = 0; i < size; i++) { uint32_t b = a + (uint32_t)i; if (!(b & 1)) dpram_write((b - 0x1c00000) >> 1, (uint8_t)(v >> (8 * i))); }
        return;
    }
#endif
    if (a >= 0x1c00000 && a < 0x1c00020) {
        for (int i = 0; i < size; i++) {
            uint32_t b = a + (uint32_t)i, lane = b & 3;
#if defined(M2_MANX) && defined(M2_DX)   /* register 4: a drive board command (src/board/cabinet.c) */
            if ((lane == 0 || lane == 2) && ((b - 0x1c00000) >> 2) * 2 + (lane >> 1) == 4) {
                extern void cabinet_command(uint8_t raw); cabinet_command((uint8_t)(v >> (8 * i)));
                { extern volatile int m1_enable; m1_enable = rd8(&m2.cpu, 0x51405a) == 0; }   /* 0 = Deluxe cabinet */
            }
#elif defined(M2_DX)   /* register 4: a drive board command (src/board/drive.c) */
            if ((lane == 0 || lane == 2) && ((b - 0x1c00000) >> 2) * 2 + (lane >> 1) == 4) {
                extern void drive_command(uint8_t raw); drive_command((uint8_t)(v >> (8 * i)));
            }
#endif
            if (lane == 0 || lane == 2) m2io_write((int)(((b - 0x1c00000) >> 2) * 2 + (lane >> 1)), (uint8_t)(v >> (8 * i)));
        }
        return;
    }
    if ((a & ~0x1ffffu) == 0x1a00000) {
        for (int i = 0; i < size; i++) comm_byte_write(a + (uint32_t)i, (uint8_t)(v >> (8 * i)));
        m2.comm_writes++;
        return;
    }
    stub_count(a, 1);
    memcpy(stub_page(a) + (a & 0xffff), &v, (size_t)size);
}

#ifdef M2_MANX
/* ONBOARD RIDER: steady hands. The rider's animation (motion table 0x45320 in the program ROM: one pointer per
 * motion to its records, 0x12C bytes each = 15 parts x 20 bytes: angles int16 at +0, +2, +4, position at +8) holds
 * both hands (parts 11 and 12) at a middle angle of exactly 90 degrees, where the other two flip from record to
 * record (in the data ROM itself): the hands snap. For the riding motions 1, 3 and 6 (the user's choice) a copy of
 * the records is kept in data memory the game does not use (0x3800000, past Manx TT's data ROMs), with each hand
 * at the angles its motion uses most; the own rider's draw reads the copy in the on-bike view (m2_hands_tab,
 * patches in tools/i960recomp.py). */
#define HANDS_COPY 0x3800000u
static uint32_t hands_src[3], hands_dst[3];
static void hands_init(void)
{
    static const int motions[3] = { 1, 3, 6 };
    uint32_t at = HANDS_COPY;
    for (int i = 0; i < 3; i++) {
        uint32_t a, b;
        memcpy(&a, m2.prog + 0x45320 + 4 * motions[i], 4);
        memcpy(&b, m2.prog + 0x45320 + 4 * (motions[i] + 1), 4);
        uint32_t n = (b - a) / 0x12c, size = n * 0x12c;
        uint8_t *src = m2.data + (a - 0x2000000), *dst = m2.data + (at - 0x2000000);
        memcpy(dst, src, size);
        for (int part = 11; part <= 12; part++) {
            uint32_t best = 0, best_n = 0;
            for (uint32_t k = 0; k < n; k++) {   /* the angles most records of this motion have */
                uint32_t cnt = 0;
                for (uint32_t j = 0; j < n; j++) cnt += !memcmp(src + k * 0x12c + part * 20, src + j * 0x12c + part * 20, 6);
                if (cnt > best_n) { best_n = cnt; best = k; }
            }
            for (uint32_t k = 0; k < n; k++) memcpy(dst + k * 0x12c + part * 20, src + best * 0x12c + part * 20, 6);
        }
        hands_src[i] = a; hands_dst[i] = at;
        at += (size + 15) & ~15u;
    }
}
uint32_t m2_hands_tab(uint32_t p)   /* a motion's records: the steady-hands copy for the own rider, on-bike */
{
    if (m2_hide_head)
        for (int i = 0; i < 3; i++) if (p == hands_src[i]) return hands_dst[i];
    return p;
}
#endif

/* ---------------- setup ---------------- */
void m2_init(const char *romdir, const char *eeprom_path)
{
#ifndef M2_DAYTONA
    m2io_init(eeprom_path);
#endif
    load_roms(romdir);
#ifdef M2_DAYTONA
    dpram_init(eeprom_path);   /* after the ROMs: a first-run EEPROM is built from the program's defaults */
#endif
#ifdef M2_MANX
    hands_init();
#endif
#if !defined(M2_MANX) && !defined(M2_DAYTONA)
    manx_init(romdir, "work/manx");   /* stage 7 (src/board/manx.c); the captured video state lives in work/manx */
#endif
    m2.ram200 = calloc(1, 0x40000);
    m2.workram = calloc(1, 0x100000);
    m2.bufferram = calloc(1, 0x20000);
    for (int i = 0; i < 0x20000 / 4; i++) ((uint32_t *)m2.bufferram)[i] = 0x07800f0f;
    m2.texram0 = calloc(0x80000, 4);
    m2.texram1 = calloc(0x80000, 4);
    m2.lumaram = calloc(1, 0x8000);
    m2.backup = calloc(1, 0x10000);
    memset(m2.backup, 0xff, 0x10000);
    I960 *c = &m2.cpu;
    map_direct(0x000000, 0x200000, m2.prog, 0x200000, 0);
#ifdef M2_DAYTONA   /* MAME model2o_mem: RAM 0x200000-0x21ffff, ROM 0x20000-0x3ffff at 0x220000 */
    map_direct(0x200000, 0x20000, m2.ram200, 0x20000, 1);
    map_direct(0x220000, 0x20000, m2.prog + 0x20000, 0x20000, 0);
#else
    map_direct(0x200000, 0x40000, m2.ram200, 0x40000, 1);
#endif
    map_direct(0x500000, 0x100000, m2.workram, 0x100000, 1);
    map_direct(0x900000, 0x80000, m2.bufferram, 0x20000, 1);
    map_direct(0x1d00000, 0x10000, m2.backup, 0x10000, 1);
    /* tilemap: tile RAM 0x1000000 mirror 0x110000, char RAM 0x1080000 mirror 0x100000 */
    m2.tile_ram = calloc(1, 0x10000);
    m2.char_ram = calloc(1, 0x80000);
    map_direct(0x1000000, 0x10000, m2.tile_ram, 0x10000, 1);
    map_direct(0x1010000, 0x10000, m2.tile_ram, 0x10000, 1);
    map_direct(0x1100000, 0x10000, m2.tile_ram, 0x10000, 1);
    map_direct(0x1110000, 0x10000, m2.tile_ram, 0x10000, 1);
    /* tile RAM writes go through m2_mmio_write, which records each tile name's writer */
    m2.tile_writer = calloc(0x4000, sizeof(uint32_t));
    m2.cpu.wpage[0x100] = m2.cpu.wpage[0x101] = m2.cpu.wpage[0x110] = m2.cpu.wpage[0x111] = NULL;
    map_direct(0x1080000, 0x80000, m2.char_ram, 0x80000, 1);
    map_direct(0x1180000, 0x80000, m2.char_ram, 0x80000, 1);
    /* palette 0x1800000-0x1803fff, colorxlat 0x1810000-0x181bfff (0x181c000 z-clip lands in this page too) */
    m2.pal_page = calloc(1, 0x10000);
    m2.xlat_page = calloc(1, 0x10000);
    map_direct(0x1800000, 0x10000, m2.pal_page, 0x10000, 1);
    map_direct(0x1810000, 0x10000, m2.xlat_page, 0x10000, 1);
    map_direct(0x2000000, 0x2000000, m2.data, 0x2000000, 0);
    map_direct(0x6000000, 0x1000000, m2.data + 0x1000000, 0x1000000, 0);
#if !defined(M2_DAYTONA)
    if (manx_grid) map_direct(MANX_GRID_ADDR, manx_grid_size, manx_grid, manx_grid_size, 0);   /* stage 7 (manx.c) */
#endif
    m2.next_vblank = FRAME_CYCLES;
    c->host = &m2;
    i960_reset(c);
    c->next_event = 0;
}
