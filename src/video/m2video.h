#ifndef M2VIDEO_H
#define M2VIDEO_H
#include <stdint.h>
#include <stddef.h>
#include "m2geo.h"

typedef struct M2Video {
    const uint8_t *tile_ram;    /* 0x10000 bytes */
    const uint8_t *char_ram;    /* 0x80000 bytes */
    const uint16_t *palette;    /* 0x2000 entries, xBBBBBGGGGGRRRRR (0x1000+ = polygon colours) */
    const uint16_t *colorxlat;  /* 0x6000 entries: R rows 0-31, G 32-63, B 64-95, 256 wide */
    const M2Frame *frame;       /* polygons from the geometrizer */
    const uint32_t *texram0, *texram1;   /* 0x80000 words each */
    const uint8_t *lumaram;     /* 0x8000 bytes */
    int crtc_x, crtc_y;         /* MAME m_crtc_xoffset / m_crtc_yoffset */
    const uint32_t *tile_writer; /* per tile name word: the game routine that wrote it */
    /* bank 1 (polygons from Manx TT models, stage 7; NULL = none): Manx TT's texture sheets, palette page,
     * colour tables and luma, laid out as the fields above */
    const uint32_t *manx_texram0, *manx_texram1;
    const uint16_t *manx_pal, *manx_xlat;
    const uint8_t *manx_luma;
    /* Daytona's sky panorama (NULL = none): 256 columns of tile names, pano_rows rows from layer 2 row 6,
     * [row * 256 + column]; the tilemap holds the 64 from pano_start on. Widescreen reads it past the 4:3 edges. */
    const uint16_t *pano;
    int pano_rows, pano_start;
} M2Video;

int  m2video_init(int gamma);   /* needs a current GL 4.3 context */
void m2video_frame(const M2Video *in, int win_w, int win_h);
/* wide_w: frame width in native pixels (496 = arcade; more = widescreen, extra shown each side);
 * aspect: shape it is shown at (0 = square pixels); res: internal scale of the 384-line grid
 * (0 = follow the window size). Call before m2video_init. */
void m2video_config(int wide_w, float aspect, int res);
/* graphics options: dither 0 = off (translucent polygons blended 50%), 1 = original (checkerboard in native
 * pixels), 2 = scaled (checkerboard in output pixels); filter 0 = nearest texels, 1 = the hardware bilinear */
void m2video_options(int dither, int filter, int aniso);
/* the last frame at native size (frame width x 384), bottom-up BGRA, for the DX cabinet visualizer's screen */
int  m2video_native_frame(uint8_t *bgra, size_t cap, int *w, int *h);

#endif
