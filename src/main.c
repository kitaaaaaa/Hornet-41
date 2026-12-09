/* Boot test: run the recompiled game for N frames, then report what it touched. */
#include <stdio.h>
#include <stdlib.h>
#include "board/model2.h"

extern int i960_profile;
void i960_profile_dump(int top);

static uint64_t stop_frame = 120;

static void report(void)
{
    printf("frames %llu, cycles %lld, ip %08x, intena %03x, TGP %s, %llu TGP cycles\n",
           (unsigned long long)m2.frame, (long long)m2.cpu.cycles, m2.cpu.ip, m2.intena,
           m2.tgp_running ? "running" : "not booted", (unsigned long long)m2.tgp.cycles);
    printf("geometrizer: %llu frames parsed; last: %d polygons, %d windows, %u commands, %u unknown raster commands\n",
           (unsigned long long)m2.geo_frames, m2.geo_frame.count, m2.geo_frame.windows, m2.geo_frame.ops, m2.geo_frame.unknown_ops);
    printf("tgp: %u words in, %u out (%u non-zero), bank writes %u, bank reads %u, last bank %08x\n", m2.tgp_in, m2.tgp_out, m2.tgp_out_nz, m2.tgp_bankw, m2.tgp_bankr, m2.tgp_last_bank);
    printf("render mode register: %08x\n", m2.render_mode);
    printf("backup 1d00000:"); for (int i = 0; i < 0x20; i++) printf(" %02x", m2.backup[i]);
    printf("\nlink mode (5fe588) %02x\n", rd8(&m2.cpu, 0x5fe588));
    if (getenv("M2_SOUND")) {
        extern void snd_stats(long long *, long long *, long *, long *);
        long long cy, sm;
        long bi, bo;
        snd_stats(&cy, &sm, &bi, &bo);
        printf("sound: %lld 68000 cycles, %lld samples (%.1f s), %ld bytes from main board, %ld bytes back\n",
               cy, sm, sm / 44100.0, bi, bo);
        extern void snd_close_wav(void);
        snd_close_wav();
    }
    if (m2.stub[0x104] && m2.stub[0x106])
        printf("sync registers: H %d, V %d\n", *(int16_t *)m2.stub[0x104], *(int16_t *)m2.stub[0x106]);
    printf("unimplemented device pages touched (reads / writes):\n");
    for (int p = 0; p < 0x10000; p++)
        if (m2.stub_reads[p] || m2.stub_writes[p])
            printf("  %08x  %8u / %8u\n", (unsigned)p << 16, m2.stub_reads[p], m2.stub_writes[p]);
    if (i960_profile) { printf("most-called functions:\n"); i960_profile_dump(400); }
}

static void on_frame(void)
{
    if (getenv("M2_PROGRESS") && m2.frame % 300 == 0) {
        extern uint32_t i960_game_frames, uart_busy_reads, uart_bytes_sent;
        static uint32_t gf0, busy0, sent0;
        fprintf(stderr, "frame %llu: game frames %u / 300, uart %u bytes, %u busy polls\n", (unsigned long long)m2.frame,
                i960_game_frames - gf0, uart_bytes_sent - sent0, uart_busy_reads - busy0);
        gf0 = i960_game_frames; busy0 = uart_busy_reads; sent0 = uart_bytes_sent;
    }
    { extern int tgp_trace; static uint64_t at; if (!at) { const char *t = getenv("TGP_TRACE_AT"); at = t ? strtoull(t, NULL, 10) : ~0ull; } if (m2.frame == at) { const char *n = getenv("TGP_TRACE_N"); tgp_trace = n ? atoi(n) : 120; } }
    if (m2.frame >= stop_frame) {
        if (getenv("M2_RAMDUMP")) { FILE *o = fopen("work/workram.bin", "wb"); if (o) { fwrite(m2.workram, 1, 0x100000, o); fclose(o); } o = fopen("work/tileram.bin", "wb"); if (o) { fwrite(m2.tile_ram, 1, 0x10000, o); fclose(o); } o = fopen("work/tilewriter.bin", "wb"); if (o) { fwrite(m2.tile_writer, 4, 0x4000, o); fclose(o); } }
        report(); exit(0);
    }
}

int main(int argc, char **argv)
{
    const char *roms = argc > 1 ? argv[1] : "roms";
    if (argc > 2) stop_frame = strtoull(argv[2], NULL, 10);
    i960_profile = getenv("I960_PROFILE") != NULL;
    { extern int m2geo_dump_frame; const char *d = getenv("M2GEO_DUMP"); if (d) m2geo_dump_frame = atoi(d); }
    m2_init(roms, getenv("M2_EEPROM"));   /* default: blank EEPROM, not saved */
    if (getenv("M2_SOUND")) { extern int snd_start(const char *, int); snd_start(roms, 0); }
    m2.on_frame = on_frame;
    { extern int m2_inf_draw, m2_max_detail; m2_inf_draw = getenv("M2_INFDRAW") != NULL; m2_max_detail = getenv("M2_MAXDETAIL") != NULL; extern float m2_cull_x; if (getenv("M2_CULLX")) m2_cull_x = (float)atof(getenv("M2_CULLX")); }   /* test switches */
    i960_run(&m2.cpu);
    return 0;
}
