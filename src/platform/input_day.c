/* Daytona USA controls -> the Model 1 I/O board's ports (src/board/dpram.c), as MAME's daytona inputs:
 *   IN0: 0x01 coin 1, 0x02 coin 2, 0x04 test, 0x08 service, 0x10 start, 0x20/0x40/0x80 VR1-3 (active low)
 *   IN1: 0x01 VR4 (active low), bits 4-6 gear (MAME daytona_gearbox_r: N 0, 1st 2, 2nd 1, 3rd 6, 4th 5)
 *   analog 0 steering 0x20-0xe0 (0x80 centre), 1 accelerator, 2 brake 0x20 (released) - 0xe0
 * Wheel: the first DirectInput game controller with force feedback (else the first one), e.g. a Thrustmaster T300.
 * Its axes and buttons come from nvram/daytona_input.ini (written with defaults on first run); pedal rest positions
 * are measured when the wheel is opened (pedals untouched), the far end is the opposite end of the axis.
 * Keyboard: arrows steer / Up gas / Down brake (also Z gas, X brake), A / S shift down / up, 1 start, 5 coin,
 *   F2 test, F3 service, Q W E R = VR1-4.  Xbox pad: left stick, RT gas, LT brake, LB / RB shift, A start, Back coin,
 *   X / Y / B VR1-3 (VR4 on the right stick click). */
#define DIRECTINPUT_VERSION 0x0800
#define INITGUID
#include <windows.h>
#include <dinput.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "input_win.h"
#include "../board/m2io.h"

LPDIRECTINPUTDEVICE8 input_wheel;   /* shared with src/platform/ffb.c */
CRITICAL_SECTION input_wheel_lock;
volatile float input_wheel_pos;      /* -1..1: the wheel's position, for the drive board's sensor (ffb.c) */
static DIJOYSTATE2 wheel_state;
static int wheel_state_ok;
int input_wheel_ff;                  /* the wheel reports force feedback */
static LPDIRECTINPUT8 di;

/* ---- settings (nvram/daytona_input.ini) ---- */
static char ax_steer[8] = "x", ax_gas[8] = "rz", ax_brake[8] = "y";
static int bt_up = 1, bt_down = 2, bt_start = 10, bt_coin = 9, bt_vr[4] = { 3, 4, 5, 6 };   /* 1-based, 0 = none */
static int steer_deg = 270;   /* wheel rotation used for full arcade lock, each side counted from centre (half each way) */
static long rest_gas = -1, rest_brake = -1;

static void load_ini(void)
{
    FILE *f = fopen("nvram/daytona_input.ini", "r");
    if (!f) {
        f = fopen("nvram/daytona_input.ini", "w");
        if (f) {
            fprintf(f, "# Daytona USA wheel settings. Axes: x y z rx ry rz s0 s1. Buttons: 1-based DirectInput numbers, 0 = none.\n"
                       "# Thrustmaster T300 defaults (PC mode): wheel X, accelerator RZ, brake Y, paddles 1/2.\n"
                       "# steer_degrees: wheel rotation from full left to full right that covers the arcade wheel's range.\n"
                       "steer=%s\ngas=%s\nbrake=%s\nshift_up=%d\nshift_down=%d\nstart=%d\ncoin=%d\nvr1=%d\nvr2=%d\nvr3=%d\nvr4=%d\nsteer_degrees=%d\n",
                    ax_steer, ax_gas, ax_brake, bt_up, bt_down, bt_start, bt_coin, bt_vr[0], bt_vr[1], bt_vr[2], bt_vr[3], steer_deg);
            fclose(f);
        }
        return;
    }
    char line[128];
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "steer=%7s", ax_steer) == 1 || sscanf(line, "gas=%7s", ax_gas) == 1 || sscanf(line, "brake=%7s", ax_brake) == 1) continue;
        sscanf(line, "shift_up=%d", &bt_up); sscanf(line, "shift_down=%d", &bt_down);
        sscanf(line, "start=%d", &bt_start); sscanf(line, "coin=%d", &bt_coin);
        sscanf(line, "vr1=%d", &bt_vr[0]); sscanf(line, "vr2=%d", &bt_vr[1]); sscanf(line, "vr3=%d", &bt_vr[2]); sscanf(line, "vr4=%d", &bt_vr[3]);
        sscanf(line, "steer_degrees=%d", &steer_deg);
    }
    fclose(f);
}

static long axis(const DIJOYSTATE2 *js, const char *n)
{
    if (!strcmp(n, "x")) return js->lX;
    if (!strcmp(n, "y")) return js->lY;
    if (!strcmp(n, "z")) return js->lZ;
    if (!strcmp(n, "rx")) return js->lRx;
    if (!strcmp(n, "ry")) return js->lRy;
    if (!strcmp(n, "rz")) return js->lRz;
    if (!strcmp(n, "s0")) return js->rglSlider[0];
    if (!strcmp(n, "s1")) return js->rglSlider[1];
    return 32767;
}

/* ---- DirectInput wheel ---- */
static GUID pick;
static int picked, picked_ff;
static BOOL CALLBACK enum_dev(LPCDIDEVICEINSTANCEA d, LPVOID ff)
{
    if (!picked || (ff && !picked_ff)) { pick = d->guidInstance; picked = 1; picked_ff = ff != NULL; fprintf(stderr, "input: %s%s\n", d->tszProductName, ff ? " (force feedback)" : ""); }
    return ff ? DIENUM_STOP : DIENUM_CONTINUE;
}
static BOOL CALLBACK set_range(LPCDIDEVICEOBJECTINSTANCEA o, LPVOID dev)
{
    DIPROPRANGE r = { { sizeof r, sizeof(DIPROPHEADER), o->dwType, DIPH_BYID }, 0, 65535 };
    IDirectInputDevice8_SetProperty((LPDIRECTINPUTDEVICE8)dev, DIPROP_RANGE, &r.diph);
    DIPROPDWORD dz = { { sizeof dz, sizeof(DIPROPHEADER), o->dwType, DIPH_BYID }, 0 };
    IDirectInputDevice8_SetProperty((LPDIRECTINPUTDEVICE8)dev, DIPROP_DEADZONE, &dz.diph);
    return DIENUM_CONTINUE;
}

static HWND input_hwnd;
static void open_wheel(HWND window)
{
    if (FAILED(DirectInput8Create(GetModuleHandleA(NULL), DIRECTINPUT_VERSION, &IID_IDirectInput8A, (void **)&di, NULL))) return;
    IDirectInput8_EnumDevices(di, DI8DEVCLASS_GAMECTRL, enum_dev, (LPVOID)1, DIEDFL_ATTACHEDONLY | DIEDFL_FORCEFEEDBACK);
    if (!picked) IDirectInput8_EnumDevices(di, DI8DEVCLASS_GAMECTRL, enum_dev, NULL, DIEDFL_ATTACHEDONLY);
    if (!picked) { fprintf(stderr, "input: no wheel or game controller found (keyboard / Xbox pad)\n"); return; }
    if (FAILED(IDirectInput8_CreateDevice(di, &pick, &input_wheel, NULL))) { input_wheel = NULL; return; }
    IDirectInputDevice8_SetDataFormat(input_wheel, &c_dfDIJoystick2);
    /* force feedback needs exclusive access; background so the wheel keeps working when the window loses focus */
    if (FAILED(IDirectInputDevice8_SetCooperativeLevel(input_wheel, window, (picked_ff ? DISCL_EXCLUSIVE : DISCL_NONEXCLUSIVE) | DISCL_BACKGROUND)))
        IDirectInputDevice8_SetCooperativeLevel(input_wheel, window, DISCL_NONEXCLUSIVE | DISCL_BACKGROUND);
    IDirectInputDevice8_EnumObjects(input_wheel, set_range, input_wheel, DIDFT_AXIS);
    if (picked_ff) {   /* the game's drive board does the centring, not the wheel's own spring */
        DIPROPDWORD ac = { { sizeof ac, sizeof(DIPROPHEADER), 0, DIPH_DEVICE }, DIPROPAUTOCENTER_OFF };
        IDirectInputDevice8_SetProperty(input_wheel, DIPROP_AUTOCENTER, &ac.diph);
    }
    input_wheel_ff = picked_ff;
    IDirectInputDevice8_Acquire(input_wheel);
}

static float steer_of(const DIJOYSTATE2 *js)
{
    /* DirectInput's 0-65535 spans the wheel's configured rotation (900 degrees: Thrustmaster's default); the arcade
       wheel's range is steer_degrees of it (ini) */
    float st = (axis(js, ax_steer) - 32767.5f) / 32767.5f * (900.0f / (float)steer_deg);
    return st < -1 ? -1 : st > 1 ? 1 : st;
}

/* poll the wheel; called each frame here and at the drive board's 976 Hz by src/platform/ffb.c's thread */
void input_wheel_poll(void)
{
    if (!input_wheel) return;
    EnterCriticalSection(&input_wheel_lock);
    DIJOYSTATE2 js;
    if (FAILED(IDirectInputDevice8_Poll(input_wheel)) || FAILED(IDirectInputDevice8_GetDeviceState(input_wheel, sizeof js, &js)))
        IDirectInputDevice8_Acquire(input_wheel);
    else { wheel_state = js; wheel_state_ok = 1; input_wheel_pos = steer_of(&js); }
    LeaveCriticalSection(&input_wheel_lock);
}

/* pedal rest = the axis end the pedal sits at; a first reading near the middle means no data yet */
static float pedal(long v, long *rest)
{
    if (*rest < 0) {
        if (labs(v - 32767) < 16384) return 0;
        *rest = v > 32767 ? 65535 : 0;
        fprintf(stderr, "input: pedal at rest %ld -> rest end %ld\n", v, *rest);
    }
    float x = (float)labs(v - *rest) / 65535.0f;
    return x > 1 ? 1 : x;
}

/* ---- XInput ---- */
typedef struct { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } XPad;
typedef struct { DWORD packet; XPad pad; } XState;
typedef DWORD (WINAPI *XInputGetStateFn)(DWORD, XState *);
static XInputGetStateFn xget;

void input_init(void) { InitializeCriticalSection(&input_wheel_lock); }   /* the wheel needs the window: opened on the first input_update */

static int key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
static float ramp(float v, int up, int down, float lo, float hi, float step)
{
    if (up && !down) v += step;
    else if (down && !up) v -= step;
    else if (v > 0) { v -= step; if (v < 0) v = 0; }
    else if (v < 0) { v += step; if (v > 0) v = 0; }
    return v < lo ? lo : v > hi ? hi : v;
}
static uint8_t to_port(float v) { int x = (int)(0x20 + v * 0xc0 + 0.5f); return (uint8_t)(x < 0x20 ? 0x20 : x > 0xe0 ? 0xe0 : x); }

static int gear;   /* 0 = N, 1-4 */
static const uint8_t gear_bits[5] = { 0, 2, 1, 6, 5 };
volatile float input_steer;   /* -1..1, what the game sees (for src/platform/ffb.c) */

void input_update(HWND window)
{
    static int started, prev_up, prev_down;
    static float k_steer, k_gas, k_brake;
    if (!started) {
        started = 1;
        input_hwnd = window;
        load_ini();
        open_wheel(window);
        static const char *dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
        for (int i = 0; i < 3 && !xget; i++) { HMODULE m = LoadLibraryA(dlls[i]); if (m) xget = (XInputGetStateFn)GetProcAddress(m, "XInputGetState"); }
    }
    int focus = GetForegroundWindow() == window;
    uint8_t in0 = 0xff, vr4 = 0;
    int up = 0, down = 0;
    float steer = 0, gas = 0, brake = 0;
    int have_wheel = 0;

    if (input_wheel) {
        input_wheel_poll();
        DIJOYSTATE2 js;
        EnterCriticalSection(&input_wheel_lock);
        js = wheel_state;
        int ok = wheel_state_ok;
        LeaveCriticalSection(&input_wheel_lock);
        if (ok) {
            have_wheel = 1;
            steer = steer_of(&js);
            gas = pedal(axis(&js, ax_gas), &rest_gas);
            brake = pedal(axis(&js, ax_brake), &rest_brake);
            #define BT(n) ((n) > 0 && (n) <= 128 && (js.rgbButtons[(n) - 1] & 0x80))
            up |= BT(bt_up); down |= BT(bt_down);
            if (BT(bt_start)) in0 &= (uint8_t)~0x10;
            if (BT(bt_coin)) in0 &= (uint8_t)~0x01;
            if (BT(bt_vr[0])) in0 &= (uint8_t)~0x20;
            if (BT(bt_vr[1])) in0 &= (uint8_t)~0x40;
            if (BT(bt_vr[2])) in0 &= (uint8_t)~0x80;
            if (BT(bt_vr[3])) vr4 = 1;
            static BYTE last[128];   /* log button numbers once, so the ini can be set up */
            for (int i = 0; i < 128; i++) { if ((js.rgbButtons[i] & 0x80) && !(last[i] & 0x80)) fprintf(stderr, "input: wheel button %d\n", i + 1); last[i] = js.rgbButtons[i]; }
        }
    }
    if (xget) {
        XState x;
        if (xget(0, &x) == 0) {
            XPad *p = &x.pad;
            if (!have_wheel) { steer = p->lx / 32767.0f; gas = p->rt / 255.0f; brake = p->lt / 255.0f; }
            up |= (p->buttons & 0x0200) != 0; down |= (p->buttons & 0x0100) != 0;
            if (p->buttons & 0x1000) in0 &= (uint8_t)~0x10;   /* A start */
            if (p->buttons & 0x0020) in0 &= (uint8_t)~0x01;   /* Back coin */
            if (p->buttons & 0x4000) in0 &= (uint8_t)~0x20;   /* X VR1 */
            if (p->buttons & 0x8000) in0 &= (uint8_t)~0x40;   /* Y VR2 */
            if (p->buttons & 0x2000) in0 &= (uint8_t)~0x80;   /* B VR3 */
            if (p->buttons & 0x0080) vr4 = 1;                 /* right stick click VR4 */
        }
    }
    if (focus) {
        k_steer = ramp(k_steer, key(VK_RIGHT), key(VK_LEFT), -1, 1, 0.08f);
        k_gas = ramp(k_gas, key(VK_UP) || key('Z'), 0, 0, 1, 0.1f);
        k_brake = ramp(k_brake, key(VK_DOWN) || key('X'), 0, 0, 1, 0.1f);
        if (k_steer != 0) steer = k_steer;
        if (k_gas > gas) gas = k_gas;
        if (k_brake > brake) brake = k_brake;
        up |= key('S'); down |= key('A');
        if (key('5')) in0 &= (uint8_t)~0x01;
        if (key('6')) in0 &= (uint8_t)~0x02;
        if (key(VK_F2)) in0 &= (uint8_t)~0x04;
        if (key(VK_F3)) in0 &= (uint8_t)~0x08;
        if (key('1')) in0 &= (uint8_t)~0x10;
        if (key('Q')) in0 &= (uint8_t)~0x20;
        if (key('W')) in0 &= (uint8_t)~0x40;
        if (key('E')) in0 &= (uint8_t)~0x80;
        if (key('R')) vr4 = 1;
    }
    if (up && !prev_up && gear < 4) gear++;
    if (down && !prev_down && gear > 1) gear--;
    prev_up = up; prev_down = down;
    input_steer = steer;
    m2_inputs.in0 = in0;
    m2_inputs.in1 = (uint8_t)(0x8e | (gear_bits[gear] << 4) | (vr4 ? 0 : 1));
    m2_inputs.in2 = 0xff;
    m2_inputs.analog[0] = to_port((steer + 1) * 0.5f);
    m2_inputs.analog[1] = to_port(gas);
    m2_inputs.analog[2] = to_port(brake);
}

unsigned input_nav(HWND window) { (void)window; return 0; }
