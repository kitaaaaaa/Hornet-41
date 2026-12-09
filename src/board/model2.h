#ifndef MODEL2_H
#define MODEL2_H
#include <stdint.h>
#include "../cpu/i960.h"
#include "../tgp/tgp.h"
#include "../video/m2geo.h"

typedef struct M2 {
    I960 cpu;
    TGP tgp;
    uint8_t *prog, *data, *copro_data, *tgp_tables;
    uint8_t *ram200, *workram, *bufferram, *backup;
    uint8_t *tile_ram, *char_ram, *pal_page, *xlat_page;   /* System 24 tilemap, palette, colour tables */
    uint32_t *tile_writer;      /* per tile name word (0x4000): return address of the game routine that wrote it */
    uint32_t *polygon_rom;      /* "polygons" 0x2000000 bytes, 32-bit words */
    uint16_t *texture_rom;      /* "textures" 0x1000000 bytes, 16-bit words */
    uint32_t *texram0, *texram1; /* texture RAM sheets, 0x80000 words each (MAME textureram0/1) */
    uint8_t *lumaram;           /* 0x8000 bytes */
    uint32_t geoctl, geocnt, geo_write_start, geo_read_start;
    M2Frame geo_frame;          /* polygons built at the last geometrizer frame start */
    uint64_t geo_frames;
    uint8_t *stub[0x10000];
    uint32_t stub_reads[0x10000], stub_writes[0x10000];
    uint32_t coproctl, coprocnt, tgp_bank, tgp_running, tgp_badreg, fifo_starve;
    uint32_t sincos_base, inv_base, isqrt_base, atan_base[4];
    uint32_t intreq, intena, videocontrol, render_mode;   /* render_mode: MAME render_mode_w bits 0, 2, 14 */
    uint32_t comm_reads, comm_writes, geo_badreg;
    uint32_t tgp_bankw, tgp_bankr, tgp_out, tgp_out_nz, tgp_in, tgp_last_bank;
    uint32_t timervals[4], timerorig[4], timerrun[4];
    int64_t timerstart[4];
    double next_vblank;
    uint64_t frame;
    void (*on_frame)(void);
} M2;

extern M2 m2;
extern int m2_segal_unlocked;   /* settings menu: Segal code counts as entered (tools/i960recomp.py) */
extern int m2_alt_color;        /* settings menu: player bike in the CPU colours (tools/i960recomp.py) */
extern int m2_max_detail;   /* no levels of detail: game-code patches in tools/i960recomp.py */
extern int m2_onboard_rider;   /* Manx TT: own bike and rider in the on-bike view, no head: patch in tools/i960recomp.py */
extern int m2_inf_draw;     /* no draw distance: game-code patches in tools/i960recomp.py */
void m2_init(const char *romdir, const char *eeprom_path);   /* eeprom_path NULL = blank, not saved */

#endif
