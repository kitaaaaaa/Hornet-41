/* In-game settings menu. Opened with F1 or pad Back+Start; the game is paused while it is up.
 *
 * Arcade settings are the test menu's GAME ASSIGNMENTS (and its coin setting's FREE PLAY). The game keeps
 * them in the 93C46 EEPROM (file layout: "S32A", magic 0xBC92, then two copies of a 36-byte record, each a
 * checksum and 34 bytes; settings at file 0x10 + k and 0x34 + k) and copies them at boot into main RAM:
 * the EEPROM image at 0x518FF0 and the live bytes the game reads (0x98760 copies them). A change here goes
 * to all three and the EEPROM file is saved, so the arcade's own test menu shows the same values.
 * The checksum is the game's (0x1F310): CRC-CCITT kept in the top half of a 32-bit value starting at
 * 0xDEBDEC00, over the 34 bytes after it.
 *
 * Port options (not arcade settings) are kept in their own small file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "menu.h"
#include "../video/glload.h"
#include "../board/model2.h"
#include "../board/m2io.h"
#include "../platform/input_win.h"
#include "../video/m2video.h"
#include "../snd/music.h"
#include "../video/m2geo.h"


/* ---------------- settings ---------------- */

/* Motor Raid DX keeps the same settings at the Twin's addresses + 0x30 (matched against its settings loader and test
 * menu) and signs its EEPROM 0x96 where the Twin uses 0x92 */
#ifdef M2_DX
#define SET_OFS 0x30u
#define EE_SIG 0x96
#else
#define SET_OFS 0u
#define EE_SIG 0x92
#endif
/* record byte k -> the live byte the game reads (copy routine 0x98760) */
static const uint32_t kLive[16] = { 0x5194b8 + SET_OFS, 0x5194ba + SET_OFS, 0x5194bb + SET_OFS, 0x5194bc + SET_OFS,
                                    0x5194bd + SET_OFS, 0x5194b9 + SET_OFS, 0x5194be + SET_OFS, 0x5194bf + SET_OFS,
                                    0x5194c4 + SET_OFS, 0x5194c5 + SET_OFS, 0x5194c7 + SET_OFS, 0x5194c0 + SET_OFS,
                                    0x5194c1 + SET_OFS, 0x5194c2 + SET_OFS, 0x5194c3 + SET_OFS, 0x5194c6 + SET_OFS };
enum { REC_COIN = 0x00, REC_COUNTRY = 0x06, REC_RACE = 0x08, REC_DIFFICULTY = 0x09, REC_ENEMY = 0x0a, REC_ADVERTISE = 0x0b, REC_ENGINE = 0x0c };
enum { COIN_DEFAULT = 11, COIN_FREE_PLAY = 26 };   /* coin/credit setting: factory default, FREE PLAY */

static uint8_t *ram(uint32_t a) { return m2.workram + (a - 0x500000u); }

static uint16_t ee_crc(const uint8_t *p, int n)
{
    uint32_t r = 0xdebdec00u;
    for (int i = 0; i < n; i++) {
        r = (r & 0xffffff00u) + p[i];
        for (int b = 0; b < 8; b++) r = r > 0x7fffffffu ? 0x10210000u + 2 * r : 2 * r;
    }
    return (uint16_t)(r >> 16);
}

static int rec_get(int k) { return *ram(kLive[k]); }

static void rec_set(int k, int v)
{
    *ram(kLive[k]) = (uint8_t)v;
    *ram(0x518ff0u + SET_OFS + 0x10 + k) = (uint8_t)v;
    *ram(0x518ff0u + SET_OFS + 0x34 + k) = (uint8_t)v;
    if (k == REC_RACE) { uint32_t m = (uint32_t)v & 1; memcpy(ram(0x518f00u + SET_OFS), &m, 4); }   /* the game's long-race flag (0x13BB0) */
    if (k == REC_COUNTRY) { uint32_t m = (uint32_t)v; memcpy(ram(0x518ef0u + SET_OFS), &m, 4); }   /* the game's region (0x13BB0) */
    uint8_t *e = m2io_eeprom();
    if (memcmp(e, "S32A", 4) || e[4] != EE_SIG || e[5] != 0xbc) return;   /* not written by the game yet */
    e[0x10 + k] = (uint8_t)v;
    e[0x34 + k] = (uint8_t)v;
    uint16_t c0 = ee_crc(e + 0x0a, 34), c1 = ee_crc(e + 0x2e, 34);
    e[0x08] = (uint8_t)c0; e[0x09] = (uint8_t)(c0 >> 8);
    e[0x2c] = (uint8_t)c1; e[0x2d] = (uint8_t)(c1 >> 8);
    /* the RAM image's checksums too, so the game never sees a mismatch */
    *ram(0x518ff8u + SET_OFS) = e[0x08]; *ram(0x518ff9u + SET_OFS) = e[0x09];
    *ram(0x51901cu + SET_OFS) = e[0x2c]; *ram(0x51901du + SET_OFS) = e[0x2d];
    m2io_eeprom_save();
}

#ifdef M2_MANX
/* Manx TT (rev D): the test menu's GAME ASSIGNMENTS are live bytes at 0x514058..0x51406A (its screen 0x70F30 copies
 * them, 0x713BC stores them back with the mirror copies below). The 93C46 EEPROM holds RAM 0x514050..0x514087 byte
 * for byte: 0x2E80 counts the save at 0x514054 and puts at 0x514050 the CRC (0x6B9B0: CCITT 0x1021, start 0xFFFF,
 * inverted) of the 54 bytes from 0x514052; checked against MAME's default file. The coin block is 0x514074..:
 * 0x51407E the COIN/CREDIT SETTING (26 = FREE PLAY, factory 0), with the values the coin screen derives from it. */
enum { MX_ADV, MX_COUNTRY, MX_COLOR, MX_RACE, MX_LAX_LAPS, MX_LAX_DIFF, MX_LAX_REV, MX_TT_LAPS, MX_TT_DIFF, MX_TT_REV, MX_START };
static const uint32_t kMxLive[] = { 0x514058, 0x514059, 0x51405c, 0x51405d, 0x514066, 0x51405e, 0x514062, 0x514067, 0x51405f,
                                    0x514063, 0x51406a };

static uint16_t mx_crc(const uint8_t *p, int n)
{
    uint32_t c = 0xffff;
    for (int i = 0; i < n; i++) {
        c ^= (uint32_t)p[i] << 8;
        for (int b = 0; b < 8; b++) c = (c & 0x8000) ? ((c << 1) ^ 0x1021) & 0xffff : (c << 1) & 0xffff;
    }
    return (uint16_t)~c;
}

static int mx_get(int k) { return *ram(kMxLive[k]); }

static void mx_store(void)   /* the test menu's mirror copies (0x71490), the CRC and the EEPROM file */
{
    *ram(0x514068) = *ram(0x514066);
    *ram(0x514060) = *ram(0x51405e);
    *ram(0x514069) = *ram(0x514067);
    *ram(0x514061) = *ram(0x51405f);
    *ram(0x514064) = *ram(0x514063);   /* the game's own save writes both revise modes here, TT last */
    uint16_t c = mx_crc(ram(0x514052), 54);
    *ram(0x514050) = (uint8_t)c; *ram(0x514051) = (uint8_t)(c >> 8);
    uint8_t *e = m2io_eeprom();
    if (e[2] != 0x38 || e[3] != 0) return;   /* not written by the game yet */
    memcpy(e, ram(0x514050), 56);
    m2io_eeprom_save();
}

static void mx_set(int k, int v) { *ram(kMxLive[k]) = (uint8_t)v; mx_store(); }

static int mx_coin_get(void) { return *ram(0x51407e) | *ram(0x51407f) << 8; }

static void mx_coin_set(int s)   /* as the coin screen (0x75D28..0x75E0C, flags 0x74D68) */
{
    uint16_t ch0 = (uint16_t)rd32(&m2.cpu, 0x74860u + 4u * s), ch1 = (uint16_t)rd32(&m2.cpu, 0x748ccu + 4u * s);
    uint16_t cr = (uint16_t)rd32(&m2.cpu, 0x74940u + 4u * s), cn = (uint16_t)rd32(&m2.cpu, 0x749b0u + 4u * s);
    uint8_t f = *ram(0x514074);
    f = ch0 == ch1 ? f | 2 : f & ~2;
    f = s == 26 ? f | 8 : f & ~8;
    *ram(0x514074) = f;
    *ram(0x51407a) = (uint8_t)cr; *ram(0x51407b) = (uint8_t)(cr >> 8);
    *ram(0x51407c) = (uint8_t)cn; *ram(0x51407d) = (uint8_t)(cn >> 8);
    *ram(0x51407e) = (uint8_t)s; *ram(0x51407f) = (uint8_t)(s >> 8);
    *ram(0x514080) = (uint8_t)ch0; *ram(0x514081) = (uint8_t)(ch0 >> 8);
    *ram(0x514082) = (uint8_t)ch1; *ram(0x514083) = (uint8_t)(ch1 >> 8);
    mx_store();
}
#endif

static const char *port_ini;
static int g_dither = 1, g_filter = 1;
/* widescreen (shape of the picture; OFF = the arcade's 496x384) and internal resolution (0 = follow the window) */
static const float kAspect[] = { 0, 16.0f / 10.0f, 16.0f / 9.0f, 21.0f / 9.0f };
enum { WIDE_N = 4 };
static int g_wide, g_res = 1;
static float g_aspect;   /* the shape in use (a --aspect value may be none of kAspect: g_wide = WIDE_N) */   /* graphics: dither 0 off, 1 original, 2 scaled; texture filter 0 off, 1 on */

#if defined(M2_MANX) && defined(M2_DX)   /* the cabinet bike (src/board/cabinet.c) */
void cabinet_set_motor_nm(float nm), cabinet_load_motor_nm(float nm), cabinet_set_rider_kg(float kg), cabinet_set_gyro(int on);
float cabinet_motor_nm(void), cabinet_rider_kg(void); int cabinet_gyro(void);
enum { MOTOR_MIN = 8, MOTOR_N = 18, LB_MIN = 90, LB_STEP = 5, LB_N = 36 };   /* 8-25 N.m; 90-265 lb */
static int rider_lb = 145;
static char kMotorText[MOTOR_N][8], kWeightText[LB_N][8];
static const char *kMotorNm[MOTOR_N], *kWeight[LB_N];
#endif
uint8_t *input_workram(void) { return m2.workram; }

static void port_save(void)
{
    FILE *f = fopen(port_ini, "w");
    if (!f) return;
    char map[256];
    music_format_map(map, sizeof map);
    fprintf(f, "# Motor Raid port options (the arcade settings are in the EEPROM file)\nsegal_unlocked=%d\nalt_color=%d\n"
            "# graphics (widescreen: 0 off, 1 16:10, 2 16:9, 3 21:9; resolution: 0 auto, n = n x 384 lines)\n"
            "max_detail=%d\ninfinite_draw=%d\ndither=%d\ntexture_filter=%d\nshallow_road=%d\nsmooth_shading=%d\n"
            "widescreen=%d\nresolution=%d\nonboard_rider=%d\nhead_tilt=%d\nhead_smoothing=%d\n"
            "# music: 1 = Manx TT songs (its sound ROMs in <roms>/manxtt); map: Motor Raid song:Manx TT song, hex (xx = none)\n"
            "manx_music=%d\nmusic_map=%s\n",
            m2_segal_unlocked, m2_alt_color, m2_max_detail, m2_inf_draw, g_dither, g_filter, m2geo_shallow_fill, m2geo_smooth_shading,
            g_wide < WIDE_N ? g_wide : 0, g_res, m2_onboard_rider, m2geo_head_tilt, m2geo_head_smooth,
            music_manx, map);
#if defined(M2_MANX) && defined(M2_DX)
    fprintf(f, "# cabinet bike: motor torque cap (N.m, 8-25), rider weight (lb), gyroscopic centring (0 off, 1 on)\n"
            "motor_nm=%d\nrider_lb=%d\ngyro=%d\n", (int)(cabinet_motor_nm() + 0.5f), rider_lb, cabinet_gyro());
#endif
    fclose(f);
}

void menu_init(const char *path)
{
    port_ini = path;
    FILE *f = fopen(path, "r");
    if (!f) { m2video_options(g_dither, g_filter); return; }
    char line[512];
    int v;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "music_map=", 10)) music_parse_map(line + 10);
        else if (sscanf(line, "manx_music=%d", &v) == 1) music_manx = v != 0;
#if defined(M2_MANX) && defined(M2_DX)
        else if (sscanf(line, "motor_nm=%d", &v) == 1) cabinet_load_motor_nm((float)v);
        else if (sscanf(line, "rider_lb=%d", &v) == 1) { if (v >= LB_MIN && v < LB_MIN + LB_N * LB_STEP) rider_lb = v / LB_STEP * LB_STEP; }
        else if (sscanf(line, "gyro=%d", &v) == 1) cabinet_set_gyro(v != 0);
#endif
        else if (sscanf(line, "segal_unlocked=%d", &v) == 1) m2_segal_unlocked = v != 0;
        else if (sscanf(line, "alt_color=%d", &v) == 1) m2_alt_color = v != 0;
        else if (sscanf(line, "max_detail=%d", &v) == 1) m2_max_detail = v != 0;
        else if (sscanf(line, "infinite_draw=%d", &v) == 1) m2_inf_draw = v != 0;
        else if (sscanf(line, "dither=%d", &v) == 1) g_dither = v < 0 || v > 2 ? 1 : v;
        else if (sscanf(line, "texture_filter=%d", &v) == 1) g_filter = v != 0;
        else if (sscanf(line, "shallow_road=%d", &v) == 1) m2geo_shallow_fill = v != 0;
        else if (sscanf(line, "smooth_shading=%d", &v) == 1) m2geo_smooth_shading = v != 0;
        else if (sscanf(line, "widescreen=%d", &v) == 1) g_wide = v < 0 || v >= WIDE_N ? 0 : v;
        else if (sscanf(line, "head_smoothing=%d", &v) == 1) m2geo_head_smooth = v < 0 || v > 3 ? 1 : v;
        else if (sscanf(line, "head_tilt=%d", &v) == 1) m2geo_head_tilt = v < 0 || v > 45 ? 0 : v / 5 * 5;
        else if (sscanf(line, "onboard_rider=%d", &v) == 1) { m2_onboard_rider = v < 0 || v > 2 ? 0 : v; m2geo_head_cam = m2_onboard_rider == 2; }
        else if (sscanf(line, "resolution=%d", &v) == 1) g_res = v < 0 || v > 8 ? 1 : v;
    fclose(f);
    m2video_options(g_dither, g_filter);
#if defined(M2_MANX) && defined(M2_DX)
    cabinet_set_rider_kg((float)rider_lb * 0.45359237f);
#endif
}

/* frame width for a shape, as --aspect always did: the 4:3 picture plus extra at the sides */
static void video_apply(void)
{
    float a = g_aspect;
    int wide_w = 496;
    if (a > 0) { if (a < 4.0f / 3.0f) a = 4.0f / 3.0f; wide_w = (int)(496.0f * a * 0.75f + 0.5f); }
    m2video_config(wide_w, a, g_res);
}

void menu_video(float *aspect, int *res, int aspect_given, int res_given)
{
    if (aspect_given) {
        g_aspect = *aspect;
        g_wide = WIDE_N;
        for (int i = 0; i < WIDE_N; i++) if (fabsf(kAspect[i] - *aspect) < 0.001f) g_wide = i;
    } else g_aspect = kAspect[g_wide];
    if (res_given) g_res = *res;
    *aspect = g_aspect;
    *res = g_res;
    video_apply();
}

/* a new shape: a normal window keeps its height and takes the shape's width (fullscreen and maximized stay) */
static void video_window(HWND hwnd)
{
    if (!(GetWindowLongA(hwnd, GWL_STYLE) & WS_CAPTION) || IsZoomed(hwnd)) return;
    RECT c;
    GetClientRect(hwnd, &c);
    int ch = c.bottom - c.top, cw = (int)(ch * (g_aspect > 0 ? g_aspect : 496.0f / 384.0f) + 0.5f);
    RECT r = { 0, 0, cw, ch };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    SetWindowPos(hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
}

/* ---------------- items ---------------- */

static const char *kDifficulty[] = { "VERY EASY", "EASY", "NORMAL", "HARD", "VERY HARD" };
static const char *kEnemy[] = { "NORMAL", "STRONG" };
static const char *kEngine[] = { "STANDARD", "HALF" };
static const char *kOnOff[] = { "OFF", "ON" };
static const char *kCountry[] = { "JAPAN", "USA", "EXPORT", "AUSTRALIA", "KOREA" };
static const char *kSegal[] = { "LOCKED", "UNLOCKED" };
static const char *kColor[] = { "NORMAL", "ALTERNATE" };
static const char *kDetail[] = { "ORIGINAL", "MAXIMUM" };
static const char *kDraw[] = { "ORIGINAL", "INFINITE" };
static const char *kDither[] = { "OFF", "ORIGINAL", "SCALED" };
static const char *kShallow[] = { "ORIGINAL", "FILLED" };
static const char *kShading[] = { "FLAT", "SMOOTH" };
static const char *kTilt[] = { "0 DEG", "5 DEG", "10 DEG", "15 DEG", "20 DEG", "25 DEG", "30 DEG", "35 DEG", "40 DEG", "45 DEG" };
static const char *kSmooth[] = { "OFF", "LOW", "MEDIUM", "HIGH" };
static const char *kOnboard[] = { "OFF", "NO HEAD", "HEAD CAMERA" };
static const char *kWide[] = { "OFF", "16:10", "16:9", "21:9", "CUSTOM" };
static const char *kRes[] = { "AUTO", "1X", "2X", "3X", "4X", "5X", "6X", "7X", "8X" };
static const char *kMusic[] = { "MOTOR RAID", "MANX TT" };
#ifdef M2_MANX   /* the test menu's value names (0x70280..) */
static const char *kMxCountry[] = { "JAPAN", "USA", "EXPORT" };
static const char *kMxRace[] = { "RACE", "T.T." };
static const char *kMxLaps[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "10" };
static const char *kMxDiff[] = { "EASY", "NORMAL", "HARD", "HARDEST" };
static const char *kMxRevise[] = { "NOT REVISE", "1 / 3", "2 / 3", "3 / 3" };
static const char *kMxColor[] = { "RED (No.1)", "BLUE (No.2)", "YELLOW (No.3)", "GREEN (No.4)", "GREEN (No.5)", "YELLOW (No.6)",
                                  "BLUE (No.7)", "RED (No.8)" };
#endif
static char kRaceText[22][12];
static const char *kRace[22];

enum { I_REC, I_MX, I_FREEPLAY, I_SEGAL, I_COLOR, I_DETAIL, I_DRAW, I_DITHER, I_FILTER, I_SHALLOW, I_SHADING, I_WIDE, I_RES, I_MUSIC, I_ONBOARD, I_TILT, I_SMOOTH, I_GRAPHICS, I_BACK, I_DEFAULTS, I_CLOSE, I_MOTOR, I_WEIGHT, I_GYRO, I_SIM };
typedef struct { const char *label, *help; int kind, rec, n; const char **names; } Item;
static const Item kItems[] = {
#ifdef M2_MANX   /* Manx TT: its test menu's GAME ASSIGNMENTS (not cabinet or link type: the build sets the cabinet) */
    { "COUNTRY", "Test menu: COUNTRY", I_MX, MX_COUNTRY, 3, kMxCountry },
    { "RACE MODE", "Test menu: RACE MODE", I_MX, MX_RACE, 2, kMxRace },
    { "LAXEY LAPS", "Test menu: LAXEY NUMBER OF LAP", I_MX, MX_LAX_LAPS, 10, kMxLaps },
    { "LAXEY DIFFICULTY", "Test menu: GAME DIFFICULTY (Laxey)", I_MX, MX_LAX_DIFF, 4, kMxDiff },
    { "LAXEY REVISE MODE", "Test menu: REVISE MODE (Laxey)", I_MX, MX_LAX_REV, 4, kMxRevise },
    { "TT LAPS", "Test menu: TT NUMBER OF LAP", I_MX, MX_TT_LAPS, 10, kMxLaps },
    { "TT DIFFICULTY", "Test menu: GAME DIFFICULTY (TT)", I_MX, MX_TT_DIFF, 4, kMxDiff },
    { "TT REVISE MODE", "Test menu: REVISE MODE (TT)", I_MX, MX_TT_REV, 4, kMxRevise },
    { "ADVERTISE SOUND", "Sound during the attract mode", I_MX, MX_ADV, 2, kOnOff },
    { "BIKE COLOR", "Test menu: BIKE COLOR (No.)", I_MX, MX_COLOR, 8, kMxColor },
    { "START SWITCH OP.", "Test menu: START SWITCH OP. (an item the arcade's test menu hides)", I_MX, MX_START, 2, kOnOff },
    { "FREE PLAY", "Start without coins", I_FREEPLAY, 0, 2, kOnOff },
#ifdef M2_DX
    { "SIMULATION VALUES", "Cabinet bike: motor torque, rider weight and gyro stabilization", I_SIM, 0, 0, NULL },
#endif
    { "GRAPHICS", "Detail, draw distance, dither and texture filtering", I_GRAPHICS, 0, 0, NULL },
    { "RESTORE DEFAULTS", "Factory settings for the game options above (not graphics)", I_DEFAULTS, 0, 0, NULL },
    { "CLOSE", "Back to the game", I_CLOSE, 0, 0, NULL },
#else
    { "LANGUAGE", "Region (test menu COUNTRY): text now, coin rules at the next start", I_REC, REC_COUNTRY, 5, kCountry },
    { "DIFFICULTY", "How hard the game is (test menu: GAME DIFFICULTY)", I_REC, REC_DIFFICULTY, 5, kDifficulty },
    { "RACE MODE", "Race length: STANDARD, LONG or a set number of laps", I_REC, REC_RACE, 22, kRace },
    { "ENEMY LEVEL", "How strong the other racers are", I_REC, REC_ENEMY, 2, kEnemy },
    { "ENGINE VOLUME", "Loudness of the engine sounds", I_REC, REC_ENGINE, 2, kEngine },
    { "ADVERTISE SOUND", "Sound during the attract mode", I_REC, REC_ADVERTISE, 2, kOnOff },
    { "FREE PLAY", "Start without coins", I_FREEPLAY, REC_COIN, 2, kOnOff },
    { "SEGAL", "Port option: the bonus course's code counts as entered", I_SEGAL, 0, 2, kSegal },
    { "BIKE COLOR", "Port option: your bike in the CPU racers' colours (next race)", I_COLOR, 0, 2, kColor },
#ifndef NO_MANX
    { "MUSIC", "Port option: Manx TT's songs in place of Motor Raid's (from the next start)", I_MUSIC, 0, 2, kMusic },
#endif
    { "GRAPHICS", "Detail, draw distance, dither and texture filtering", I_GRAPHICS, 0, 0, NULL },
    { "RESTORE DEFAULTS", "Factory settings for the game options above (not graphics)", I_DEFAULTS, 0, 0, NULL },
    { "CLOSE", "Back to the game", I_CLOSE, 0, 0, NULL },
#endif
};
enum { NITEMS = sizeof kItems / sizeof kItems[0] };
static const Item kGfx[] = {
    { "DETAIL", "MAXIMUM: every racer at full detail (no levels of detail)", I_DETAIL, 0, 2, kDetail },
    { "DRAW DISTANCE", "INFINITE: the whole course and its objects every frame", I_DRAW, 0, 2, kDraw },
    { "DITHER", "Translucent polygons: OFF blends, ORIGINAL arcade pixels, SCALED fine", I_DITHER, 0, 3, kDither },
    { "TEXTURE FILTER", "ON: the hardware's bilinear filtering; OFF: sharp texels", I_FILTER, 0, 2, kOnOff },
    { "SHALLOW ROAD", "FILLED: no gaps where the road is seen nearly edge-on (arcade: ORIGINAL)", I_SHALLOW, 0, 2, kShallow },
    { "SHADING", "SMOOTH: curved models blended across faces (arcade: FLAT, one shade per face)", I_SHADING, 0, 2, kShading },
#ifdef M2_MANX
    { "ONBOARD RIDER", "On-bike view: your bike and rider drawn, no head; HEAD CAMERA: the view moves with the head (arcade: OFF)", I_ONBOARD, 0, 3, kOnboard },
    { "HEAD TILT", "HEAD CAMERA: how far the view is turned up from where the head looks", I_TILT, 0, 10, kTilt },
    { "HEAD SMOOTHING", "HEAD CAMERA: how gently the view follows the head", I_SMOOTH, 0, 4, kSmooth },
#endif
    { "WIDESCREEN", "Picture shape: the 4:3 arcade picture widened at the sides (OFF: arcade)", I_WIDE, 0, WIDE_N, kWide },
    { "RESOLUTION", "Internal resolution: 1X = the arcade's 496x384; AUTO follows the window", I_RES, 0, 9, kRes },
    { "BACK", "Back to the settings", I_BACK, 0, 0, NULL },
};
enum { NGFX = sizeof kGfx / sizeof kGfx[0] };
#if defined(M2_MANX) && defined(M2_DX)
static const Item kSim[] = {
    { "MOTOR TORQUE", "Cabinet bike: the most the motor holds against your lean (a long push beats it)", I_MOTOR, 0, MOTOR_N, kMotorNm },
    { "RIDER WEIGHT", "Cabinet bike: your weight, which tips the bike and lets you push the motor round", I_WEIGHT, 0, LB_N, kWeight },
    { "GYRO STABILIZATION", "Cabinet bike: the wheels' gyroscopic pull upright and steadying at the game's speed", I_GYRO, 0, 2, kOnOff },
    { "BACK", "Back to the settings", I_BACK, 0, 0, NULL },
};
enum { NSIM = sizeof kSim / sizeof kSim[0] };
#endif

static int item_get(const Item *it)
{
    switch (it->kind) {
    case I_REC: { int v = rec_get(it->rec); return v < it->n ? v : it->n - 1; }
#ifdef M2_MANX
    case I_MX: { int v = mx_get(it->rec); return v < it->n ? v : it->n - 1; }
    case I_FREEPLAY: return mx_coin_get() == 26;
#else
    case I_FREEPLAY: return rec_get(REC_COIN) == COIN_FREE_PLAY;
#endif
    case I_SEGAL: return m2_segal_unlocked;
    case I_COLOR: return m2_alt_color;
    case I_DETAIL: return m2_max_detail;
    case I_DRAW: return m2_inf_draw;
    case I_DITHER: return g_dither;
    case I_FILTER: return g_filter;
    case I_SHALLOW: return m2geo_shallow_fill;
    case I_SHADING: return m2geo_smooth_shading;
    case I_WIDE: return g_wide;
    case I_RES: return g_res;
    case I_MUSIC: return music_manx;
    case I_ONBOARD: return m2_onboard_rider;
    case I_TILT: return m2geo_head_tilt / 5;
    case I_SMOOTH: return m2geo_head_smooth;
#if defined(M2_MANX) && defined(M2_DX)
    case I_MOTOR: return (int)(cabinet_motor_nm() + 0.5f) - MOTOR_MIN;
    case I_WEIGHT: return (rider_lb - LB_MIN) / LB_STEP;
    case I_GYRO: return cabinet_gyro();
#endif
    }
    return 0;
}

static void item_set(const Item *it, int v)
{
    switch (it->kind) {
    case I_REC: rec_set(it->rec, v); break;
#ifdef M2_MANX
    case I_MX: mx_set(it->rec, v); break;
    case I_FREEPLAY: mx_coin_set(v ? 26 : 0); break;
#else
    case I_FREEPLAY: rec_set(REC_COIN, v ? COIN_FREE_PLAY : COIN_DEFAULT); break;
#endif
    case I_SEGAL: m2_segal_unlocked = v; port_save(); break;
    case I_COLOR: m2_alt_color = v; if (v) m2.workram[0x17168] |= 4; else m2.workram[0x17168] &= (uint8_t)~4; port_save(); break;
    case I_DETAIL: m2_max_detail = v; port_save(); break;
    case I_DRAW: m2_inf_draw = v; port_save(); break;
    case I_DITHER: g_dither = v; m2video_options(g_dither, g_filter); port_save(); break;
    case I_FILTER: g_filter = v; m2video_options(g_dither, g_filter); port_save(); break;
    case I_SHALLOW: m2geo_shallow_fill = v; port_save(); break;
    case I_SHADING: m2geo_smooth_shading = v; port_save(); break;
    case I_WIDE: g_wide = v; g_aspect = kAspect[v]; video_apply(); port_save(); break;
    case I_RES: g_res = v; video_apply(); port_save(); break;
    case I_MUSIC: music_manx = v; port_save(); break;
    case I_TILT: m2geo_head_tilt = v * 5; port_save(); break;
    case I_SMOOTH: m2geo_head_smooth = v; port_save(); break;
    case I_ONBOARD: m2_onboard_rider = v; m2geo_head_cam = v == 2; port_save(); break;
#if defined(M2_MANX) && defined(M2_DX)
    case I_MOTOR: cabinet_set_motor_nm((float)(MOTOR_MIN + v)); port_save(); break;
    case I_WEIGHT: rider_lb = LB_MIN + v * LB_STEP; cabinet_set_rider_kg((float)rider_lb * 0.45359237f); port_save(); break;
    case I_GYRO: cabinet_set_gyro(v); port_save(); break;
#endif
    }
}

static void defaults(void)
{
#ifdef M2_MANX   /* the game's factory settings (0x2EC0; coin 0x74E08), cabinet, link and calibration left alone */
    *ram(0x514058) = 1;
    *ram(0x514059) = 0; *ram(0x51405c) = 0; *ram(0x51405d) = 0; *ram(0x51406a) = 0;
    for (int k = 0; k < 4; k++) { *ram(0x514066 + k) = 1; *ram(0x514062 + k) = 2; *ram(0x51405e + k) = 1; }
    mx_coin_set(0);
    return;
#endif
    rec_set(REC_COUNTRY, 0);
    rec_set(REC_DIFFICULTY, 2);
    rec_set(REC_RACE, 0);
    rec_set(REC_ENEMY, 0);
    rec_set(REC_ENGINE, 0);
    rec_set(REC_ADVERTISE, 1);
    rec_set(REC_COIN, COIN_DEFAULT);
    m2_segal_unlocked = 0;
    m2_alt_color = 0;
    port_save();
}

/* ---------------- drawing ---------------- */

#define GL_R8 0x8229
#define GL_RED 0x1903
#define GL_CLAMP_TO_EDGE 0x812F
enum { AT_W = 1024, AT_H = 512, CELL_W = 64, CELL_H = 64, FONT_PX = 44 };
static struct {
    GLuint prog, vao, vbo, tex;
    GLint uScreen, uFont;
    float adv[96];          /* glyph advance, atlas pixels */
    float *v; int nv, cap;
    int ok;
} G;

static const char *kVs =
    "#version 430 core\n"
    "layout(location = 0) in vec2 aPos;\n"
    "layout(location = 1) in vec2 aUV;\n"
    "layout(location = 2) in vec4 aCol;\n"
    "uniform vec2 uScreen;\n"
    "out vec2 vUV; out vec4 vCol;\n"
    "void main() { vUV = aUV; vCol = aCol; gl_Position = vec4(aPos.x / uScreen.x * 2.0 - 1.0, 1.0 - aPos.y / uScreen.y * 2.0, 0.0, 1.0); }\n";
static const char *kFs =
    "#version 430 core\n"
    "uniform sampler2D uFont;\n"
    "in vec2 vUV; in vec4 vCol; out vec4 o;\n"
    "void main() { float a = vUV.x < 0.0 ? 1.0 : texture(uFont, vUV).r; o = vec4(vCol.rgb, vCol.a * a); }\n";

static GLuint shader(GLenum t, const char *src)
{
    GLuint s = glCreateShader(t);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[1024]; glGetShaderInfoLog(s, sizeof log, NULL, log); fprintf(stderr, "menu shader: %s\n", log); }
    return s;
}

/* the font: a Windows font drawn once into an atlas, 16 x 6 cells for characters 32..127 */
static void build_font(void)
{
    HDC dc = CreateCompatibleDC(NULL);
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), AT_W, -AT_H, 1, 32, BI_RGB } };
    uint32_t *px = NULL;
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    HGDIOBJ obm = SelectObject(dc, bm);
    HFONT f = CreateFontA(-FONT_PX, 0, 0, 0, FW_HEAVY, TRUE, 0, 0, ANSI_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                          ANTIALIASED_QUALITY, DEFAULT_PITCH, "Arial");
    HGDIOBJ of = SelectObject(dc, f);
    memset(px, 0, (size_t)AT_W * AT_H * 4);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    for (int ch = 32; ch < 128; ch++) {
        int i = ch - 32, x = (i % 16) * CELL_W, y = (i / 16) * CELL_H;
        char s = (char)ch;
        SIZE sz;
        GetTextExtentPoint32A(dc, &s, 1, &sz);
        G.adv[i] = (float)sz.cx;
        TextOutA(dc, x + 4, y + 4, &s, 1);
    }
    GdiFlush();
    uint8_t *a = malloc((size_t)AT_W * AT_H);
    for (int i = 0; i < AT_W * AT_H; i++) a[i] = (uint8_t)(px[i] >> 8);   /* green channel of white text */
    glGenTextures(1, &G.tex);
    glBindTexture(GL_TEXTURE_2D, G.tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, AT_W, AT_H, 0, GL_RED, GL_UNSIGNED_BYTE, a);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    free(a);
    SelectObject(dc, of); DeleteObject(f);
    SelectObject(dc, obm); DeleteObject(bm);
    DeleteDC(dc);
}

static int gfx_init(void)
{
    if (G.ok) return 1;
    G.prog = glCreateProgram();
    GLuint vs = shader(GL_VERTEX_SHADER, kVs), fs = shader(GL_FRAGMENT_SHADER, kFs);
    glAttachShader(G.prog, vs); glAttachShader(G.prog, fs);
    glLinkProgram(G.prog);
    GLint ok = 0;
    glGetProgramiv(G.prog, GL_LINK_STATUS, &ok);
    if (!ok) { fprintf(stderr, "menu: shader link failed\n"); return 0; }
    G.uScreen = glGetUniformLocation(G.prog, "uScreen");
    G.uFont = glGetUniformLocation(G.prog, "uFont");
    glGenVertexArrays(1, &G.vao);
    glGenBuffers(1, &G.vbo);
    glBindVertexArray(G.vao);
    glBindBuffer(GL_ARRAY_BUFFER, G.vbo);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 8 * sizeof(float), (void *)0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 8 * sizeof(float), (void *)(2 * sizeof(float)));
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 8 * sizeof(float), (void *)(4 * sizeof(float)));
    glEnableVertexAttribArray(0); glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
    build_font();
    for (int i = 0; i < 22; i++) {
        if (i == 0) strcpy(kRaceText[i], "STANDARD");
        else if (i == 1) strcpy(kRaceText[i], "LONG");
        else snprintf(kRaceText[i], sizeof kRaceText[i], i == 2 ? "%d LAP" : "%d LAPS", i - 1);
        kRace[i] = kRaceText[i];
    }
#if defined(M2_MANX) && defined(M2_DX)
    for (int i = 0; i < MOTOR_N; i++) { snprintf(kMotorText[i], sizeof kMotorText[i], "%d NM", MOTOR_MIN + i); kMotorNm[i] = kMotorText[i]; }
    for (int i = 0; i < LB_N; i++) { snprintf(kWeightText[i], sizeof kWeightText[i], "%d LB", LB_MIN + i * LB_STEP); kWeight[i] = kWeightText[i]; }
#endif
    G.ok = 1;
    return 1;
}

static void vtx(float x, float y, float u, float v, const float *c)
{
    if (G.nv + 1 > G.cap) { G.cap = G.cap ? G.cap * 2 : 4096; G.v = realloc(G.v, (size_t)G.cap * 8 * sizeof(float)); }
    float *o = &G.v[G.nv++ * 8];
    o[0] = x; o[1] = y; o[2] = u; o[3] = v; o[4] = c[0]; o[5] = c[1]; o[6] = c[2]; o[7] = c[3];
}

static void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, const float *c)
{
    vtx(x0, y0, u0, v0, c); vtx(x1, y0, u1, v0, c); vtx(x1, y1, u1, v1, c);
    vtx(x0, y0, u0, v0, c); vtx(x1, y1, u1, v1, c); vtx(x0, y1, u0, v1, c);
}

static void rect(float x0, float y0, float x1, float y1, const float *c) { quad(x0, y0, x1, y1, -1, -1, -1, -1, c); }

/* slanted bar, like the game's own banners */
static void slant(float x0, float y0, float x1, float y1, float k, const float *c)
{
    vtx(x0 + k, y0, -1, -1, c); vtx(x1 + k, y0, -1, -1, c); vtx(x1, y1, -1, -1, c);
    vtx(x0 + k, y0, -1, -1, c); vtx(x1, y1, -1, -1, c); vtx(x0, y1, -1, -1, c);
}

static float text_w(const char *s, float px)
{
    float w = 0, k = px / FONT_PX;
    for (; *s; s++) if ((unsigned char)*s >= 32 && (unsigned char)*s < 128) w += G.adv[*s - 32] * k;
    return w;
}

static void text(float x, float y, const char *s, float px, const float *c)
{
    float k = px / FONT_PX;
    for (; *s; s++) {
        if ((unsigned char)*s < 32 || (unsigned char)*s >= 128) continue;
        int i = *s - 32;
        float cx = (float)((i % 16) * CELL_W), cy = (float)((i / 16) * CELL_H);
        quad(x - 4 * k, y - 4 * k, x + (CELL_W - 4) * k, y + (CELL_H - 4) * k,
             cx / AT_W, cy / AT_H, (cx + CELL_W) / AT_W, (cy + CELL_H) / AT_H, c);
        x += G.adv[i] * k;
    }
}

static void text_shadow(float x, float y, const char *s, float px, const float *c)
{
    static const float sh[4] = { 0, 0, 0, 0.8f };
    text(x + px * 0.06f, y + px * 0.06f, s, px, sh);
    text(x, y, s, px, c);
}

static void draw_menu(int w, int h, const Item *items, int n, const char *title, int sel, float t)
{
    static const float dim[4] = { 0, 0, 0, 0.6f }, panel[4] = { 0.05f, 0.05f, 0.07f, 0.93f },
        orange[4] = { 1.0f, 0.42f, 0.0f, 1 }, red[4] = { 0.78f, 0.08f, 0.04f, 1 }, white[4] = { 1, 1, 1, 1 },
        grey[4] = { 0.62f, 0.62f, 0.66f, 1 }, yellow[4] = { 1.0f, 0.82f, 0.2f, 1 }, line[4] = { 1, 1, 1, 0.08f };
    G.nv = 0;
    float s = h / 768.0f;
    if (w / 1024.0f < s) s = w / 1024.0f;
    float fit = n > 12 ? 12.0f / n : 1.0f, fs = 30 * s * fit;   /* rows shrink past 12 items to keep the panel on screen */
    float pw = 820 * s, row = 44 * s * fit, ph = 150 * s + row * n + 70 * s;
    float px0 = (w - pw) / 2, py0 = (h - ph) / 2, px1 = px0 + pw, py1 = py0 + ph;
    rect(0, 0, (float)w, (float)h, dim);
    rect(px0, py0, px1, py1, panel);
    /* header: orange banner with the title */
    slant(px0, py0 + 24 * s, px0 + pw * 0.62f, py0 + 92 * s, 22 * s, orange);
    rect(px0, py0 + 92 * s, px1, py0 + 96 * s, orange);
    text_shadow(px0 + 40 * s, py0 + 32 * s, title, 50 * s, white);
#if defined(M2_MANX) && defined(M2_DX)
    text(px0 + pw * 0.66f, py0 + 52 * s, "MANX TT  DX", 26 * s, grey);
#elif defined(M2_MANX)
    text(px0 + pw * 0.66f, py0 + 52 * s, "MANX TT  TWIN", 26 * s, grey);
#else
    text(px0 + pw * 0.66f, py0 + 52 * s, "MOTOR RAID", 26 * s, grey);
#endif
    float y = py0 + 130 * s;
    for (int i = 0; i < n; i++, y += row) {
        const Item *it = &items[i];
        int on = i == sel;
        if (on) {
            float pulse = 0.85f + 0.15f * (float)sin(t * 6.0);
            float c[4] = { red[0] * pulse, red[1], red[2], 1 };
            slant(px0 + 20 * s, y, px1 - 40 * s, y + row - 6 * s, 14 * s, c);
        } else if (i < n - 1) rect(px0 + 40 * s, y + row - 4 * s, px1 - 40 * s, y + row - 3 * s, line);
        float ty = y + (row - 6 * s - fs) / 2 - 2 * s;
        text_shadow(px0 + 56 * s, ty, it->label, fs, on ? white : grey);
        if (it->kind == I_GRAPHICS || it->kind == I_SIM) text_shadow(px1 - 78 * s, ty, ">", fs, on ? white : grey);
        if (it->n) {
            const char *v = it->names[item_get(it)];
            float vw = text_w(v, fs), vx = px1 - 90 * s - vw;
            text_shadow(vx, ty, v, fs, on ? yellow : white);
            if (on) {
                text_shadow(vx - 40 * s, ty, "<", fs, white);
                text_shadow(px1 - 78 * s, ty, ">", fs, white);
            }
        }
    }
    /* help line */
    rect(px0, py1 - 62 * s, px1, py1 - 60 * s, line);
    text(px0 + 40 * s, py1 - 50 * s, items[sel].help, 22 * s, grey);
    const char *keys = items != kItems ? "UP/DOWN  LEFT/RIGHT  ESC: BACK  F1: CLOSE" : "UP/DOWN  LEFT/RIGHT  F1 OR ESC: CLOSE";
    text(px1 - 40 * s - text_w(keys, 18 * s), py1 - 24 * s, keys, 18 * s, grey);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w, h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(G.prog);
    glUniform2f(G.uScreen, (float)w, (float)h);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, G.tex);
    glUniform1i(G.uFont, 0);
    glBindVertexArray(G.vao);
    glBindBuffer(GL_ARRAY_BUFFER, G.vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)((size_t)G.nv * 8 * sizeof(float)), G.v, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, G.nv);
    glDisable(GL_BLEND);
}

/* ---------------- loop ---------------- */

void menu_poll(HWND hwnd, HDC dc, void (*redraw)(int w, int h))
{
    static unsigned prev;
    unsigned nav = input_nav(hwnd);
    unsigned pressed = nav & ~prev;
    prev = nav;
    if (!(pressed & NAV_MENU) || !gfx_init()) return;
    int sel = 0, open = 1, hold = 0;
    const Item *items = kItems;
    int n = NITEMS;
    unsigned last = nav;
    LARGE_INTEGER f, t0, now;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    while (open || nav) {   /* after closing, keep the game paused until every button is let go */
        MSG msg;
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        nav = input_nav(hwnd);
        unsigned p = nav & ~last;
        /* held up/down/left/right repeat */
        unsigned dirs = nav & (NAV_UP | NAV_DOWN | NAV_LEFT | NAV_RIGHT);
        if (dirs && dirs == (last & (NAV_UP | NAV_DOWN | NAV_LEFT | NAV_RIGHT))) { if (++hold > 18 && hold % 4 == 0) p |= dirs; }
        else hold = 0;
        last = nav;
        if (open) {
            const Item *it = &items[sel];
            if (p & NAV_UP) sel = (sel + n - 1) % n;
            if (p & NAV_DOWN) sel = (sel + 1) % n;
            if (it->n && (p & (NAV_LEFT | NAV_RIGHT))) {
                int v = item_get(it) + ((p & NAV_RIGHT) ? 1 : -1);
                item_set(it, (v + it->n) % it->n);
                if (it->kind == I_WIDE) video_window(hwnd);
            }
            if (p & NAV_OK) {
                if (it->kind == I_DEFAULTS) defaults();
                else if (it->kind == I_CLOSE) open = 0;
                else if (it->kind == I_GRAPHICS) { items = kGfx; n = NGFX; sel = 0; p = 0; }
#if defined(M2_MANX) && defined(M2_DX)
                else if (it->kind == I_SIM) { items = kSim; n = NSIM; sel = 0; p = 0; }
#endif
                else if (it->kind == I_BACK) p = NAV_BACK;
                else if (it->n) { item_set(it, (item_get(it) + 1) % it->n); if (it->kind == I_WIDE) video_window(hwnd); }
            }
            if ((p & NAV_BACK) && items != kItems) {   /* back to the settings, on the submenu's own entry */
                int from = items == kGfx ? I_GRAPHICS : I_SIM;
                items = kItems; n = NITEMS;
                for (sel = 0; kItems[sel].kind != from; sel++) {}
            } else if (p & (NAV_MENU | NAV_BACK)) open = 0;
        }
        RECT r;
        GetClientRect(hwnd, &r);
        int w = r.right - r.left, h = r.bottom - r.top;
        redraw(w, h);
        QueryPerformanceCounter(&now);
        if (open) draw_menu(w, h, items, n, items == kGfx ? "GRAPHICS" : items != kItems ? "SIMULATION" : "SETTINGS", sel, (double)(now.QuadPart - t0.QuadPart) / (double)f.QuadPart);
        { extern void cabscreen_publish_window(int w, int h); cabscreen_publish_window(w, h); }   /* a DX cabinet visualizer's screen */
        SwapBuffers(dc);
        Sleep(15);
    }
    prev = 0;
}
