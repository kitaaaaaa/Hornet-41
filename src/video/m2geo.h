/* Model 2 geometrizer + 3D rasterizer front end (polygon list builder). */
#ifndef M2GEO_H
#define M2GEO_H
#include <stdint.h>

typedef struct M2Poly {
    float x[8], y[8], z[8], u[8], v[8];   /* camera space after clipping; u/v in Model 2 texels * 8 (as MAME pu/pv) */
    int n;
    uint16_t th[4];                        /* texture header */
    uint8_t luma;
    float lum[8];                          /* SMOOTH SHADING: brightness per corner (-1 = flat, the hardware) */
    int32_t texlod;
    int16_t viewport[4], center[2];
    uint16_t zsort;                        /* 4.12 z-sort value */
    uint16_t window;
    uint8_t bank;                          /* 0 = Motor Raid's video state, 1 = Manx TT's (stage 7, src/board/manx.c) */
    uint8_t layer;                         /* port extension (src/video/m2video.c): 0 object, 1 ground, 2 car shadow, 3 car body, 4 wheel */
} M2Poly;

typedef struct M2Frame {
    M2Poly *polys;
    int count, cap;
    int windows;                           /* highest window index used (MAME cur_window) */
    uint32_t ops, unknown_ops, last_unknown;
} M2Frame;

typedef struct M2GeoSources {
    const uint32_t *bufferram;             /* 0x8000 words */
    uint32_t read_start;                   /* byte offset of the list in buffer RAM */
    const uint32_t *polygon_rom;  uint32_t polygon_rom_mask;   /* in words */
    const uint16_t *texture_rom;  uint32_t texture_rom_mask;   /* in u16 */
    uint32_t master_z_clip;                /* 0x181c000; 0xff = off */
} M2GeoSources;

#define M2GEO_BANK1_WORD 0x600000u     /* polygon ROM words from here are Manx TT models (bank 1) */
extern int m2geo_wide_extra;   /* widescreen: pixels added each side of full-width viewports */
extern int m2geo_smooth_shading;   /* graphics option SMOOTH SHADING (src/video/m2geo.c smooth_prepass) */
extern int m2geo_shallow_fill;   /* graphics option SHALLOW ROAD (src/video/m2geo.c parse_object) */
extern int m2geo_head_cam;   /* Manx TT HEAD CAMERA (src/video/m2geo.c) */
extern int m2geo_head_tilt;   /* its tilt up, degrees */
extern int m2geo_head_smooth;   /* its smoothing, 0..3 */
extern int m2geo_log_objects;
#include <stdio.h>
extern FILE *m2geo_export;   /* model export: objects of the frame parsed are listed here */
const uint16_t *m2geo_texture_ram(void);
const uint32_t *m2geo_pram(int k);   /* polygon RAM 0 / 1 (0x8000 words), for the model export */   /* diagnostic: print the objects of the next frame parsed */

/* Runs MAME's geo_parse over the list: render_frame_start, then every command until END. */
void m2geo_parse(const M2GeoSources *src, M2Frame *out);

#endif
