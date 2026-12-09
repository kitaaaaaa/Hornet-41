/* Keyboard and XInput controller -> Model 2A I/O ports for Motor Raid.
 * Port layout follows MAME's motoraid inputs (manxtt + Punch/Kick):
 *   IN0: 0x01 coin 1, 0x02 coin 2, 0x04 test, 0x08 service, 0x40 Start/VR (active low)
 *   IN1: 0x10 Punch, 0x20 Kick (active low)
 *   analog 0 throttle (0 = released), 1 brake, 2 bank (0x80 centre, reversed: left = higher)
 * Keys ramp the analog values each frame instead of jumping to the ends. */
#include <windows.h>
#include <stdint.h>
#include <math.h>
#include <string.h>
#include "input_win.h"
#include "../board/m2io.h"

typedef struct {
    WORD buttons;
    BYTE lt, rt;
    SHORT lx, ly, rx, ry;
} XPad;
typedef struct { DWORD packet; XPad pad; } XState;
typedef DWORD (WINAPI *XInputGetStateFn)(DWORD, XState *);
static XInputGetStateFn xget;
typedef struct { WORD left, right; } XVib;
typedef DWORD (WINAPI *XInputSetStateFn)(DWORD, XVib *);
static XInputSetStateFn xset;
volatile float input_rumble;   /* 0..1, pad rumble (set by the DX build's drive board, src/board/drive.c) */

enum { XB_UP = 0x0001, XB_DOWN = 0x0002, XB_LEFT = 0x0004, XB_RIGHT = 0x0008, XB_START = 0x0010, XB_BACK = 0x0020,
       XB_A = 0x1000, XB_B = 0x2000, XB_X = 0x4000, XB_Y = 0x8000 };

static float throttle, brake, bank;   /* keyboard ramps: 0..1, 0..1, -1..1 */
volatile int input_bike_locked;       /* the cabinet bike is held centred (DX drive board, src/board/drive.c) */

void input_init(void)
{
    static const char *dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
    for (int i = 0; i < 3 && !xget; i++) {
        HMODULE m = LoadLibraryA(dlls[i]);
        if (m) { xget = (XInputGetStateFn)GetProcAddress(m, "XInputGetState"); xset = (XInputSetStateFn)GetProcAddress(m, "XInputSetState"); }
    }
}

static int key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

static float ramp(float v, int up, int down, float lo, float hi, float step)
{
    if (up && !down) v += step;
    else if (down && !up) v -= step;
    else if (v > 0) { v -= step; if (v < 0) v = 0; }   /* return to rest */
    else if (v < 0) { v += step; if (v > 0) v = 0; }
    return v < lo ? lo : v > hi ? hi : v;
}

void input_update(HWND window)
{
    /* focus: this window, or a DX cabinet visualizer showing this game on its cabinet screen (src/main_win.c) */
    extern HWND cabscreen_input_window(void);
    HWND fg = GetForegroundWindow();
    int focus = fg == window || (fg && fg == cabscreen_input_window());
    int kb = focus;
    uint8_t in0 = 0xff, in1 = 0xff;
    int coin = 0, start = 0, test = 0, service = 0, punch = 0, kick = 0;
    int up = 0, down = 0, left = 0, right = 0;
    if (kb) {
        coin = key('5');
        start = (key(VK_RETURN) && !key(VK_MENU)) || key('1');   /* Alt+Enter is fullscreen */
        test = key(VK_F2);
        service = key(VK_F3);   /* F1 opens the settings menu */
        punch = key('Z') || key('J');
        kick = key('X') || key('K');
        up = key(VK_UP) || key('W');
        down = key(VK_DOWN) || key('S');
        left = key(VK_LEFT) || key('A');
        right = key(VK_RIGHT) || key('D');
    }
    /* keyboard analog ramps, about 0.25 s from rest to full */
    throttle = ramp(throttle, up, 0, 0, 1, 0.07f);
    brake = ramp(brake, down, 0, 0, 1, 0.07f);
    bank = ramp(bank, right, left, -1, 1, 0.07f);
    float t = throttle, b = brake, lean = bank;

    XState xs;
    if (xget && focus) {
        for (DWORD i = 0; i < 4; i++) {
            if (xget(i, &xs) != 0) continue;
            XPad *p = &xs.pad;
            float rt = p->rt / 255.0f, lt = p->lt / 255.0f;
            float lx = p->lx / 32767.0f;
            if (p->buttons & XB_LEFT) lx = -1;
            if (p->buttons & XB_RIGHT) lx = 1;
            if (rt > t) t = rt;
            if (lt > b) b = lt;
            if (lx < -0.001f || lx > 0.001f) lean = lx;
            if (p->buttons & XB_X) punch = 1;
            if (p->buttons & XB_A) kick = 1;
            if ((p->buttons & (XB_START | XB_BACK)) == (XB_START | XB_BACK)) continue;   /* settings menu */
            if (p->buttons & XB_START) start = 1;
            if (p->buttons & XB_BACK) coin = 1;
        }
    }
    if (coin) in0 &= (uint8_t)~0x01;
    if (test) in0 &= (uint8_t)~0x04;
    if (service) in0 &= (uint8_t)~0x08;
    if (start) in0 &= (uint8_t)~0x40;
    if (punch) in1 &= (uint8_t)~0x10;
    if (kick) in1 &= (uint8_t)~0x20;
    m2_inputs.in0 = in0;
    m2_inputs.in1 = in1;
    m2_inputs.analog[0] = (uint8_t)(t * 255.0f + 0.5f);
    m2_inputs.analog[1] = (uint8_t)(b * 255.0f + 0.5f);
    /* cabinet bike (user's choices; same model as the Manx TT Deluxe cabinet): a rigid bike on a pivot, inertia 1;
     * the rider pulls it towards stick * full lean like a spring Kr, up to Kr (full strength); friction 2 * sqrt(Kr),
     * critically damped (the ~0.2 s feel); the rider's weight tips it outward with 25% of their strength at full
     * lean; a centring force of half the rider's pull (Motor Raid sends no force feedback, so it is constant: full
     * stick holds about 80% lean); hard end stops at full lean. input_bike_locked (set by the DX build's drive board,
     * src/board/drive.c): the motor holds the bike centred at full stiffness and the rider's pull doesn't count */
    static float blean, bvel;
    static LARGE_INTEGER qpf, last;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!qpf.QuadPart) QueryPerformanceFrequency(&qpf);
    float dt = last.QuadPart ? (float)(now.QuadPart - last.QuadPart) / (float)qpf.QuadPart : 0.0f;
    last = now;
    if (dt > 0.1f) dt = 0.1f;
#if defined(M2_MANX) && defined(M2_DX)   /* Manx TT DX: the motorised Deluxe bike (src/board/cabinet.c) */
    { extern float cabinet_step(float stick, float dt), cabinet_rumble(void); extern void cabinet_set_speed(float ms);
      extern uint8_t *input_workram(void);
      float v; memcpy(&v, input_workram() + (0x578a3cu - 0x500000u), 4);   /* the player's bike speed, m/s (bike 0 + 0x1C) */
      cabinet_set_speed(v);
      blean = cabinet_step(lean, dt); (void)bvel; input_rumble = cabinet_rumble(); }
#else
    {
        const float Kr = 100.0f, C = 20.0f, WEIGHT = 0.25f * Kr, CENTRE = 0.5f * Kr;
        for (float left = dt; left > 0; left -= 0.001f) {
            float h = left < 0.001f ? left : 0.001f;
            float rider = input_bike_locked ? 0.0f : Kr * (lean - blean);
            if (rider > Kr) rider = Kr;
            if (rider < -Kr) rider = -Kr;
            float acc = rider - (input_bike_locked ? Kr : CENTRE) * blean + WEIGHT * blean - C * bvel;
            bvel += acc * h;
            blean += bvel * h;
            if (blean > 1.0f) { blean = 1.0f; if (bvel > 0) bvel = 0; }
            if (blean < -1.0f) { blean = -1.0f; if (bvel < 0) bvel = 0; }
        }
    }
#endif
    lean = blean;
    {   /* pad rumble (force feedback), sent only when it changes */
        static WORD prev_r;
        float rv = input_rumble;
        WORD r = (WORD)((rv < 0 ? 0 : rv > 1 ? 1 : rv) * 65535.0f);
        if (xset && r != prev_r) for (DWORD i = 0; i < 4; i++) { XVib vib = { r, r }; xset(i, &vib); }
        prev_r = r;
    }
    /* bank: 0x80 centre; MAME's PORT_REVERSE makes left the higher value */
    int v = 0x80 - (int)(lean * 127.0f);
    m2_inputs.analog[2] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* Settings menu: navigation buttons held now (keys while the window has focus, and every pad) */
unsigned input_nav(HWND window)
{
    unsigned b = 0;
    extern HWND cabscreen_input_window(void);
    HWND fg = GetForegroundWindow();
    if (fg != window && !(fg && fg == cabscreen_input_window())) return 0;   /* also a DX cabinet visualizer showing this game */
    if (key(VK_UP) || key('W')) b |= NAV_UP;
    if (key(VK_DOWN) || key('S')) b |= NAV_DOWN;
    if (key(VK_LEFT) || key('A')) b |= NAV_LEFT;
    if (key(VK_RIGHT) || key('D')) b |= NAV_RIGHT;
    if ((key(VK_RETURN) && !key(VK_MENU)) || key(VK_SPACE)) b |= NAV_OK;
    if (key(VK_ESCAPE) || key(VK_BACK)) b |= NAV_BACK;
    if (key(VK_F1)) b |= NAV_MENU;
    XState xs;
    for (DWORD i = 0; xget && i < 4; i++) {
        if (xget(i, &xs) != 0) continue;
        XPad *p = &xs.pad;
        if (p->buttons & XB_UP || p->ly > 16000) b |= NAV_UP;
        if (p->buttons & XB_DOWN || p->ly < -16000) b |= NAV_DOWN;
        if (p->buttons & XB_LEFT || p->lx < -16000) b |= NAV_LEFT;
        if (p->buttons & XB_RIGHT || p->lx > 16000) b |= NAV_RIGHT;
        if (p->buttons & XB_A) b |= NAV_OK;
        if (p->buttons & XB_B) b |= NAV_BACK;
        if ((p->buttons & (XB_START | XB_BACK)) == (XB_START | XB_BACK)) b |= NAV_MENU;
    }
    return b;
}
