/* Daytona USA (Revision A) in a window: the recompiled game on the original Model 2 board, drawn by the OpenGL
 * renderer from the Motor Raid port (src/video/m2video.c). Based on the Gunblade NY port's window program.
 *
 * usage: daytona.exe [romdir] [--scale N] [--no-gamma] [--res N|auto] [--aspect W:H] [--shot FRAME file.bmp]
 *   --res N|auto  internal resolution, N x 384 lines, or auto to match the window
 *   --aspect W:H  widescreen, e.g. 16:9 or 21:9: the 4:3 picture is widened at the sides
 *   (--res / --aspect replace the saved nvram/daytona_port.ini settings for this run; options as in the Motor Raid port)
 *   --shot   save the window at that frame as a 24-bit BMP, then exit
 * Controls: src/platform/input_day.c. Force feedback: src/platform/ffb.c. Alt+Enter: fullscreen.
 * Messages go to work/daytona_log.txt; settings (EEPROM) to nvram/daytona_eeprom.bin. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board/model2.h"
#include "board/dpram.h"
#include "video/glload.h"
#include "video/m2video.h"
#include "platform/input_win.h"
#include "snd/sndboard.h"

void ffb_init(HWND window);

static HWND hwnd;
static HDC dc;
static LARGE_INTEGER freq, next_tick;
static double frame_ticks;
static uint64_t shot_frame;
static const char *shot_path;

static void save_shot(int w, int h)
{
    int stride = (w * 3 + 3) & ~3;
    uint8_t *px = malloc((size_t)stride * h);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, w, h, 0x80E0 /* GL_BGR */, GL_UNSIGNED_BYTE, px);
    FILE *f = fopen(shot_path, "wb");
    if (f) {
        uint32_t size = 54 + (uint32_t)(stride * h);
        uint8_t hd[54] = { 'B', 'M' };
        memcpy(hd + 2, &size, 4); hd[10] = 54; hd[14] = 40;
        memcpy(hd + 18, &w, 4); memcpy(hd + 22, &h, 4); hd[26] = 1; hd[28] = 24;
        fwrite(hd, 1, 54, f); fwrite(px, 1, (size_t)stride * h, f); fclose(f);
        printf("saved %s at frame %llu (%d polygons, %d windows)\n", shot_path, (unsigned long long)m2.frame,
               m2.geo_frame.count, m2.geo_frame.windows);
        fflush(stdout);
    }
    free(px);
    ExitProcess(0);
}

static void toggle_fullscreen(HWND h)   /* Alt+Enter: borderless fullscreen on the window's monitor, and back */
{
    static WINDOWPLACEMENT saved = { sizeof saved };
    LONG style = GetWindowLongA(h, GWL_STYLE);
    if (style & WS_OVERLAPPEDWINDOW) {
        MONITORINFO mi = { sizeof mi };
        if (!GetWindowPlacement(h, &saved) || !GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi)) return;
        SetWindowLongA(h, GWL_STYLE, (style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        SetWindowLongA(h, GWL_STYLE, (style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(h, &saved);
        SetWindowPos(h, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_CLOSE || msg == WM_DESTROY) ExitProcess(0);
    if (msg == WM_SYSKEYDOWN && wp == VK_RETURN && (lp & (1 << 29))) {
        if (!(lp & (1 << 30))) toggle_fullscreen(h);
        return 0;
    }
    if (msg == WM_SYSCHAR && wp == '\r') return 0;
    return DefWindowProcA(h, msg, wp, lp);
}

/* M2_SCRIPT="first-last:name,...": hold coin / start / gas inputs over frame ranges (test runs) */
static void script_inputs(void)
{
    static const char *s;
    static int checked;
    if (!checked) { checked = 1; s = getenv("M2_SCRIPT"); }
    for (const char *p = s; p && *p;) {
        unsigned long long a = 0, b = 0;
        char name[16] = { 0 };
        int n = 0;
        if (sscanf(p, "%llu-%llu:%15[a-z0-9]%n", &a, &b, name, &n) < 3) break;
        p += n;
        if (*p == ',') p++;
        if (m2.frame < a || m2.frame > b) continue;
        if (!strcmp(name, "coin")) m2_inputs.in0 &= (uint8_t)~0x01;
        else if (!strcmp(name, "start")) m2_inputs.in0 &= (uint8_t)~0x10;
        else if (!strcmp(name, "gas")) m2_inputs.analog[1] = 0xe0;
        else if (!strcmp(name, "left")) m2_inputs.analog[0] = 0x20;
        else if (!strcmp(name, "right")) m2_inputs.analog[0] = 0xe0;
        else if (!strcmp(name, "center")) m2_inputs.analog[0] = 0x80;     /* test runs (car physics log) */
        else if (!strcmp(name, "lefthalf")) m2_inputs.analog[0] = 0x58;
        else if (!strcmp(name, "righthalf")) m2_inputs.analog[0] = 0xa8;
        else if (!strcmp(name, "brake")) m2_inputs.analog[2] = 0x98;
        else if (!strcmp(name, "halfgas")) m2_inputs.analog[1] = 0x78;
        else if (!strncmp(name, "gear", 4) && name[4] >= '1' && name[4] <= '4') {   /* shifter position (input_day.c) */
            static const uint8_t bits[5] = { 0, 2, 1, 6, 5 };
            m2_inputs.in1 = (uint8_t)((m2_inputs.in1 & ~0x70) | (bits[name[4] - '0'] << 4));
        }
    }
}

/* diagnostic: M2_CARLOG=file appends, every frame, the frame number, the analog inputs, the player car record
 * (0x300 bytes at [0x501220]) and the globals the car physics reads (tools/daytona_ac.py checks its Lua against it) */
static void car_log(void)
{
    static FILE *f;
    static int checked;
    if (!checked) { checked = 1; const char *p = getenv("M2_CARLOG"); if (p) f = fopen(p, "wb"); }
    if (!f) return;
    static const uint32_t glob[] = { 0x501000, 0x501004, 0x501008, 0x501050, 0x501054, 0x501058, 0x501088, 0x501090,
                                     0x5010c4, 0x5010d0, 0x501460, 0x501464, 0x501ab0, 0x501ab8, 0x5fe120, 0x5fe5e0,
                                     0x5018a4, 0x5018a8, 0x501100, 0x501104, 0x501108, 0x50110c, 0x540027, 0x501220 };
    uint32_t rec[2 + 24 + 0xc0];
    uint32_t base = rd32(&m2.cpu, 0x501220);
    rec[0] = (uint32_t)m2.frame;
    rec[1] = m2_inputs.analog[0] | m2_inputs.analog[1] << 8 | m2_inputs.analog[2] << 16;
    for (int i = 0; i < 24; i++) rec[2 + i] = rd32(&m2.cpu, glob[i]);
    for (int i = 0; i < 0xc0; i++) rec[26 + i] = base ? rd32(&m2.cpu, base + 4 * i) : 0;
    fwrite(rec, 4, sizeof rec / 4, f);
}

static void on_frame(void)
{
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    input_update(hwnd);
    script_inputs();
    car_log();
    RECT r;
    GetClientRect(hwnd, &r);
    /* 3D screen offsets from the tile chip's sync registers (MAME horizontal_sync_w / vertical_sync_w),
       with the Motor Raid port's base values: crtc_x = 84 + H, crtc_y = 130 + V */
    int16_t hs = m2.stub[0x104] ? *(int16_t *)m2.stub[0x104] : 0, vs = m2.stub[0x106] ? *(int16_t *)m2.stub[0x106] : 0;
    M2Video in = { m2.tile_ram, m2.char_ram, (const uint16_t *)m2.pal_page, (const uint16_t *)m2.xlat_page,
                   &m2.geo_frame, (const uint32_t *)m2.texram0, (const uint32_t *)m2.texram1, m2.lumaram, 84 + hs, 130 + vs,
                   NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0, 0 };
    {   /* the sky panorama, as the game's column writer 0x1DFD0 reads it: [[0x5FE5E4]] + 8 = 8 segments of 32 columns,
         * each {+4 rows, +8 columns, +0xC names [row][column]}, written to layer 2 from row 6; the tilemap holds
         * the 64 columns from (-[0x5FE11A] >> 8) & 255 */
        static uint16_t pano[64 * 256];
        uint32_t p = rd32(&m2.cpu, 0x5fe5e4), r13 = p ? rd32(&m2.cpu, p) : 0;
        if (r13 && rd32(&m2.cpu, r13 + 8)) {
            int rows = (int)rd32(&m2.cpu, rd32(&m2.cpu, r13 + 8) + 4), ok = rows > 0 && rows <= 58;
            for (int s = 0; s < 8 && ok; s++) {
                uint32_t seg = rd32(&m2.cpu, r13 + 8 + 4 * s);
                if (!seg || (int)rd32(&m2.cpu, seg + 4) != rows || rd32(&m2.cpu, seg + 8) != 32) { ok = 0; break; }
                for (int row = 0; row < rows; row++)
                    for (int c = 0; c < 32; c++) {
                        uint32_t a = seg + 0xc + 2 * (row * 32 + c);
                        pano[row * 256 + s * 32 + c] = (uint16_t)(rd32(&m2.cpu, a & ~3u) >> ((a & 2) * 8));
                    }
            }
            if (ok) { in.pano = pano; in.pano_rows = rows; in.pano_start = ((0x10000 - (rd32(&m2.cpu, 0x5fe118) >> 16)) & 0xffff) >> 8; }
        }
    }
    m2video_frame(&in, r.right - r.left, r.bottom - r.top);
    if (shot_path && m2.frame >= shot_frame) save_shot(r.right - r.left, r.bottom - r.top);
    SwapBuffers(dc);
    LARGE_INTEGER now;   /* pace to the board's frame rate */
    QueryPerformanceCounter(&now);
    next_tick.QuadPart += (LONGLONG)frame_ticks;
    if (now.QuadPart > next_tick.QuadPart + (LONGLONG)(frame_ticks * 4)) next_tick = now;
    while (!shot_path && now.QuadPart < next_tick.QuadPart) {
        LONGLONG left = (next_tick.QuadPart - now.QuadPart) * 1000 / freq.QuadPart;
        if (left > 2) Sleep((DWORD)(left - 1));
        QueryPerformanceCounter(&now);
    }
    {   /* diagnostic: how many of the last 300 frames had a 3D picture different from the one before */
        static uint32_t last_hash; static int changed;
        uint32_t h = 2166136261u;
        const uint8_t *b = (const uint8_t *)m2.geo_frame.polys;
        size_t n = (size_t)m2.geo_frame.count * sizeof(M2Poly);
        for (size_t i = 0; i < n; i += 4) h = (h ^ b[i]) * 16777619u;
        if (h != last_hash) changed++;
        last_hash = h;
        if ((m2.frame % 300) == 0) { fprintf(stderr, "3D: %d of 300 frames new\n", changed); changed = 0; }
    }
    {   /* diagnostic: M2_TGPTRACE=frame prints the next 60000 words sent to and from the TGP from that frame on */
        static long long at = -2; extern int tgp_trace;
        if (at == -2) { const char *e = getenv("M2_TGPTRACE"); at = e ? atoll(e) : -1; }
        if (at >= 0 && m2.frame == (unsigned long long)at) tgp_trace = 60000;
    }
    {   /* diagnostic: M2_POLYDUMP=frame writes that frame's polygon list to work/polys.txt */
        static long long dump_at = -2;
        if (dump_at == -2) { const char *e = getenv("M2_POLYDUMP"); dump_at = e ? atoll(e) : -1; }
        if (dump_at >= 0 && m2.frame == (unsigned long long)dump_at) {
            FILE *o = fopen("work/polys.txt", "w");
            for (int i = 0; o && i < m2.geo_frame.count; i++) {
                const M2Poly *p = &m2.geo_frame.polys[i];
                float zmin = 1e30f, xs = 0, ys = 0;
                for (int k = 0; k < p->n; k++) { if (p->z[k] < zmin) zmin = p->z[k]; xs += p->x[k] / p->z[k]; ys += p->y[k] / p->z[k]; }
                fprintf(o, "%d n %d th %04x %04x %04x %04x luma %02x z %.1f sx %.3f sy %.3f win %d\n", i, p->n, p->th[0], p->th[1],
                        p->th[2], p->th[3], p->luma, zmin, xs / p->n, ys / p->n, p->window);
            }
            if (o) fclose(o);
            o = fopen("work/dump_luma.bin", "wb"); if (o) { fwrite(m2.lumaram, 1, 0x8000, o); fclose(o); }
            o = fopen("work/dump_pal.bin", "wb"); if (o) { fwrite(m2.pal_page, 1, 0x4000, o); fclose(o); }
            o = fopen("work/dump_xlat.bin", "wb"); if (o) { fwrite(m2.xlat_page, 1, 0xc000, o); fclose(o); }
        }
    }
    if ((m2.frame % 300) == 0)
        fprintf(stderr, "frame %llu, %d polygons, %d windows\n", (unsigned long long)m2.frame, m2.geo_frame.count, m2.geo_frame.windows);
}

/* port options (nvram/daytona_port.ini), as in the Motor Raid port: widescreen 0 off, 1 16:10, 2 16:9, 3 21:9;
 * resolution 0 auto, n = n x 384 lines; dither 0 off (translucent polygons blended 50%), 1 original, 2 scaled;
 * texture_filter 0 nearest, 1 bilinear (original); anisotropy 1 off .. 16; draw_distance 0 original, 1 whole course;
 * lod 0 original, 1 always the full models */
static const float kAspect[] = { 0, 16.0f / 10.0f, 16.0f / 9.0f, 21.0f / 9.0f };
static int port_wide, port_res = 1, port_dither = 1, port_filter = 1, port_aniso = 1;
extern int m2_inf_draw, m2_max_detail;

static void port_load(void)
{
    FILE *f = fopen("nvram/daytona_port.ini", "r");
    if (!f) {
        f = fopen("nvram/daytona_port.ini", "w");
        if (f) {
            fprintf(f, "# Daytona USA port options (the arcade settings are in the EEPROM file)\n"
                       "# graphics (widescreen: 0 off, 1 16:10, 2 16:9, 3 21:9; resolution: 0 auto, n = n x 384 lines;\n"
                       "# dither: 0 off = translucent polygons blended 50%%, 1 original checkerboard, 2 checkerboard in output pixels)\n"
                       "# texture_filter: 0 nearest, 1 bilinear (original); anisotropy: 1 off .. 16\n"
                       "# draw_distance: 0 original, 1 the whole course; lod: 0 original, 1 always the full car models\n"
                       "widescreen=%d\nresolution=%d\ndither=%d\ntexture_filter=%d\nanisotropy=%d\ndraw_distance=%d\nlod=%d\n",
                       port_wide, port_res, port_dither, port_filter, port_aniso, m2_inf_draw, m2_max_detail);
            fclose(f);
        }
        return;
    }
    char line[256]; int v;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "widescreen=%d", &v) == 1) port_wide = v < 0 || v > 3 ? 0 : v;
        else if (sscanf(line, "resolution=%d", &v) == 1) port_res = v < 0 ? 1 : v;
        else if (sscanf(line, "dither=%d", &v) == 1) port_dither = v < 0 || v > 2 ? 1 : v;
        else if (sscanf(line, "texture_filter=%d", &v) == 1) port_filter = v != 0;
        else if (sscanf(line, "anisotropy=%d", &v) == 1) port_aniso = v < 1 ? 1 : v > 16 ? 16 : v;
        else if (sscanf(line, "draw_distance=%d", &v) == 1) m2_inf_draw = v != 0;
        else if (sscanf(line, "lod=%d", &v) == 1) m2_max_detail = v != 0;
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    const char *roms = "roms";
    int gamma = 1, scale = 2, res = -1;
    float aspect = -1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--no-gamma")) gamma = 0;
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) scale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--res") && i + 1 < argc) { i++; res = !strcmp(argv[i], "auto") ? 0 : atoi(argv[i]); if (res < 0) res = 1; }
        else if (!strcmp(argv[i], "--aspect") && i + 1 < argc) {
            float aw = 0, ah = 0;
            if (sscanf(argv[++i], "%f:%f", &aw, &ah) == 2 && aw > 0 && ah > 0) aspect = aw / ah;
        }
        else if (!strcmp(argv[i], "--shot") && i + 2 < argc) { shot_frame = strtoull(argv[++i], NULL, 10); shot_path = argv[++i]; }
        else roms = argv[i];
    }
    if (scale < 1) scale = 1;
    CreateDirectoryA("work", NULL);
    if (!shot_path) { freopen("work/daytona_log.txt", "w", stderr); setvbuf(stderr, NULL, _IONBF, 0); }
    WNDCLASSA wc = { CS_OWNDC, wndproc, 0, 0, GetModuleHandleA(NULL), NULL, LoadCursor(NULL, IDC_ARROW), NULL, NULL, "daytona" };
    RegisterClassA(&wc);
    CreateDirectoryA("nvram", NULL);
    port_load();
    if (aspect < 0) aspect = kAspect[port_wide];
    if (res < 0) res = port_res;
    /* widescreen: the arcade picture fills 4:3, the frame grows sideways to the asked shape */
    if (aspect > 0 && aspect < 4.0f / 3.0f) aspect = 4.0f / 3.0f;
    { extern float m2_cull_x; if (aspect > 0) m2_cull_x = 4.0f / 3.0f / aspect; }
    m2video_config(aspect > 0 ? (int)(496.0f * aspect * 0.75f + 0.5f) : 496, aspect, res);
    m2video_options(port_dither, port_filter, port_aniso);
    int ww = aspect > 0 ? (int)(384 * scale * aspect + 0.5f) : 496 * scale;
    RECT r = { 0, 0, ww, 384 * scale };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    hwnd = CreateWindowA("daytona", "Daytona USA", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                         r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    HGLRC rc;
    if (!gl_create_context(hwnd, &dc, &rc)) return 1;
    gl_swap_interval(0);
    if (!m2video_init(gamma)) return 1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&next_tick);
    frame_ticks = (double)freq.QuadPart * 656.0 * 424.0 / 16000000.0;
    CreateDirectoryA("nvram", NULL);
    m2_init(roms, "nvram/daytona_eeprom.bin");
    input_init();
    if (!shot_path) ffb_init(hwnd);
    if (!snd_start(roms, !shot_path)) fprintf(stderr, "sound board failed to start; running without sound\n");
    m2.on_frame = on_frame;
    i960_run(&m2.cpu);
    return 0;
}
