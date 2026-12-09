/* Daytona USA force feedback: the cabinet's drive board (838-10646, MAME sj25_0207_01) running its own program,
 * epr-16488a.ic12, on a Z80 core (src/cpu/z80.c, from the Virtual-On port), with the PC wheel as its motor and
 * steering sensor.
 *
 * Drive board, from MAME's maps and the board program (tools/z80dis.py):
 *   Z80 at 4 MHz: ROM 0x0000-0x7fff, RAM 0xe000-0xffff; I/O 0x00 watchdog, 0x20-0x2f 315-5296 #1, 0x40-0x4f
 *   315-5296 #2, 0x80-0x83 MSM6253 ADC (channel 0 = wheel position, read MSB first on D0 by 0x090a).
 *   #1 port G (0x26): DIP switches (0x05aa: bit 3 off = power-on calibration, bits 0-2 strength, bits 6-7 test);
 *   #1 port H (0x27): command byte from the game (via the I/O board, DPRAM byte 0x11); #1 port D (0x23): reply.
 *   #2 port G (0x46): motor: bits 0-5 = inverted power 0-0x3f, bit 7 low = toward lower wheel positions (left),
 *   bit 6 low = toward higher (right), both high = off (0x04e7 ramps the power one step per interrupt).
 *   #2 ports C/D: the board's 2-digit LED (7-segment codes at 0x070a), not shown here.
 * Interrupt: 4 MHz / 4096 = 976.5625 Hz. MAME uses vblank, but the program's own timing only fits the faster
 * tick: calibration waits 0x3d0 = 976 ticks (one second) per step, its error LED toggles every 128 ticks, the
 * centre-wobble check counts 49-293 ticks.
 * Power-on: the board calibrates by pushing the wheel left, then right, until it moves 0x10 from centre (as the
 * cabinet does when switched on); it reads the PC wheel's position, so it measures the PC wheel. If the wheel
 * moves the wrong way during that, the force direction is flipped and the board restarted (logged).
 *
 * Output: one DirectInput constant force on the wheel axis, magnitude = power / 63 x gain (nvram/daytona_input.ini
 * ffb_gain, percent, default 100; during calibration also x calib_gain, percent, default 200). */
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <mmsystem.h>
#include <dinput.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "../cpu/z80.h"
#include "../board/dpram.h"

extern LPDIRECTINPUTDEVICE8 input_wheel;
extern int input_wheel_ff;
extern volatile float input_wheel_pos;   /* -1..1, the wheel's own position (src/platform/input_day.c) */
extern CRITICAL_SECTION input_wheel_lock;
extern void input_wheel_poll(void);

static Z80 z;
static uint8_t rom[0x8000], rom_orig[0x8000], ram[0x2000];   /* rom_orig: as read, for the ROM check after a reset */
static uint8_t io1[16], io2[16], dir1, dir2;
static volatile uint8_t cmd_latch;
static uint8_t adc_shift;
static uint8_t dip = 0xff;           /* all switches off */
static int gain = 100;
static int calib_gain = 200;   /* extra force while the board calibrates, percent (ini calib_gain) */
static int nodz_done;   /* deadzone bytes changed (drive_nodeadzone) */
static volatile int motor_dir, motor_pow;   /* 0 off, 1 left, 2 right; 0-63 */
static int flip;                     /* force sign correction found during calibration */
static int calib_adc;                /* wheel position when calibration started */
static volatile int calib;                  /* 0 before the calibration routine (0x05aa), 1 in it, 2 after it (0x065d) */
static LPDIRECTINPUTEFFECT eff;

static uint8_t wheel_adc(void)
{
    float p = input_wheel_pos;
    int x = (int)(0x80 + p * 0x60 + 0.5f);   /* the game's steering scale: 0x20-0xe0, centre 0x80 */
    return (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x);
}

static uint8_t rd(void *c, uint16_t a) { (void)c; return a < 0x8000 ? rom[a] : a >= 0xe000 ? ram[a - 0xe000] : 0xff; }
static void wr(void *c, uint16_t a, uint8_t v) { (void)c; if (a >= 0xe000) ram[a - 0xe000] = v; }

static uint8_t chip_read(uint8_t *r, uint8_t dir, int o, int which)
{
    o &= 0xf;
    if (o < 8) {
        if (dir & (1 << o)) return r[o];
        if (which == 1 && o == 6) return dip;
        if (which == 1 && o == 7) return cmd_latch;
        return 0xff;
    }
    if (o >= 8 && o < 12) return (uint8_t)"SEGA"[o - 8];
    if (o == 0xc || o == 0xe) return r[0xe];
    return dir;
}

static void motor(uint8_t v)
{
    int pow = (~v) & 0x3f, d = !(v & 0x80) ? 1 : !(v & 0x40) ? 2 : 0;
    motor_dir = d; motor_pow = d ? pow : 0;
}

static uint8_t in(void *c, uint16_t port)
{
    (void)c; port &= 0xff;
    if (port >= 0x20 && port < 0x30) return chip_read(io1, dir1, port - 0x20, 1);
    if (port >= 0x40 && port < 0x50) return chip_read(io2, dir2, port - 0x40, 2);
    if (port >= 0x80 && port < 0x84) { uint8_t b = adc_shift >> 7; adc_shift <<= 1; return (uint8_t)(b | 0xfe); }
    return 0xff;
}

static void out(void *c, uint16_t port, uint8_t v)
{
    (void)c; port &= 0xff;
    if (port >= 0x20 && port < 0x30) { int o = port - 0x20; if (o == 0xd || o == 0xf) dir1 = v; else io1[o] = v; }
    else if (port >= 0x40 && port < 0x50) {
        int o = port - 0x40;
        if (o == 0xd || o == 0xf) dir2 = v;
        else { io2[o] = v; if (o == 6 && (dir2 & 0x40)) motor(v); }
    }
    else if (port >= 0x80 && port < 0x84) adc_shift = (port & 3) == 0 ? wheel_adc() : 0xff;
}

static void board_reset(void)
{
    memset(ram, 0, sizeof ram); memset(io1, 0, sizeof io1); memset(io2, 0, sizeof io2);
    dir1 = dir2 = 0; motor_dir = motor_pow = 0; calib = 0;
    memcpy(rom, rom_orig, sizeof rom); nodz_done = 0;
    z80_reset(&z);
}

/* one board interrupt period: 4096 cycles */
/* applied once the board has passed its power-on ROM check (0x0121: the XOR of bytes 0x0000-0x0AEE must be 0,
 * else error 0x0A9A), which the changed bytes would fail */
static void drive_nodeadzone(void)
{
    /* no centring deadzone (user's choice). The board program's own: the wheel's side of centre (0x027D: e135
         * 2 above centre + 2, 1 at or below centre - 3, else 0) and the spring of mode 0x38 (0x0356: nothing under 8
         * from centre, then a ramp from distance 8 to 0x18, 0x03B5); the side-driven pushes (0x0423) ramp from 3 to
         * 0x15. Now: any distance off centre has a side, and each ramp starts at distance 1 (shifted in by its
         * deadzone, the same curve past it). */
        static const struct { uint16_t a; uint8_t from, to; } nodz[] = {
            { 0x0292, 0x02, 0x00 }, { 0x029b, 0x05, 0x01 },   /* side: above centre / below centre */
            { 0x035a, 0x08, 0x01 },                           /* mode 0x38: spring from distance 1 */
            { 0x03b9, 0x18, 0x11 }, { 0x03be, 0x07, 0x00 },   /* its ramp, 7 nearer centre */
            { 0x043a, 0x15, 0x13 }, { 0x043f, 0x02, 0x00 },   /* the side-driven ramp, 2 nearer centre */
        };
        for (size_t i = 0; i < sizeof nodz / sizeof nodz[0]; i++) {
            if (rom[nodz[i].a] == nodz[i].from) rom[nodz[i].a] = nodz[i].to;
            else fprintf(stderr, "ffb: drive ROM byte %04x is %02x, not %02x: deadzone left as is\n", nodz[i].a, rom[nodz[i].a], nodz[i].from);
        }
}

static void board_tick(void)
{
    z.irq = 1;
    int64_t end = z.cycles + 4096;
    while (z.cycles < end) {
        if (z.pc == 0x013b && !nodz_done) { drive_nodeadzone(); nodz_done = 1; }   /* past the ROM check */
        if (z.pc == 0x05aa && !calib) { calib = 1; calib_adc = wheel_adc(); }
        else if (z.pc == 0x065d && calib == 1) calib = 2;
        z.cycles += z80_step(&z);
    }
}

static void set_force(int dir, int pow)
{
    if (!eff) return;
    LONG mag = (LONG)((int64_t)pow * DI_FFNOMINALMAX / 63 * gain / 100 * (calib == 1 ? calib_gain : 100) / 100);
    if (mag > DI_FFNOMINALMAX) mag = DI_FFNOMINALMAX;
    /* DirectInput: a positive force on the X axis comes from +X, pushing the wheel toward -X (left) */
    if (dir == 2) mag = -mag;
    else if (dir == 0) mag = 0;
    if (flip) mag = -mag;
    DICONSTANTFORCE cf = { mag };
    LONG dirs[1] = { 1 };
    DWORD axes[1] = { DIJOFS_X };
    DIEFFECT e = { sizeof e, DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS };
    e.cAxes = 1; e.rgdwAxes = axes; e.rglDirection = dirs;
    e.cbTypeSpecificParams = sizeof cf; e.lpvTypeSpecificParams = &cf;
    HRESULT hr = IDirectInputEffect_SetParameters(eff, &e, DIEP_TYPESPECIFICPARAMS);
    if (FAILED(hr)) {
        static int logged;
        HRESULT ha = IDirectInputDevice8_Acquire(input_wheel), hs = IDirectInputEffect_Start(eff, 1, 0);
        if (logged < 20) { logged++; fprintf(stderr, "ffb: force not set (%08lx); acquire %08lx, start %08lx\n", (unsigned long)hr, (unsigned long)ha, (unsigned long)hs); }
    }
}

static DWORD WINAPI drive_thread(LPVOID arg)
{
    (void)arg;
    timeBeginPeriod(1);
    LARGE_INTEGER f, t0, now;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    int64_t ticks = 0;
    int last_dir = -1, last_pow = -1, calib_logged = 0;
    for (;;) {
        QueryPerformanceCounter(&now);
        int64_t due = (int64_t)((double)(now.QuadPart - t0.QuadPart) / (double)f.QuadPart * 976.5625);
        if (due - ticks > 50) ticks = due - 1;   /* fell far behind (debugger, sleep): don't race to catch up */
        while (ticks < due) {
            input_wheel_poll();
            board_tick();
            ticks++;
            if (calib == 1 && ticks % 977 == 0)   /* calibration trace: one line a second */
                fprintf(stderr, "ffb: calibrating: motor %s power %d/63, wheel %02x (start %02x)\n",
                        motor_dir == 1 ? "left" : motor_dir == 2 ? "right" : "off", motor_pow, wheel_adc(), calib_adc);
            /* calibration: the board pushes left first; if the wheel goes right instead,
               the force sign is the other way round on this wheel */
            if (calib == 1 && motor_dir == 1 && wheel_adc() >= calib_adc + 0x18) {
                flip = !flip;
                fprintf(stderr, "ffb: wheel moved right under a left push: force direction flipped, drive board restarted\n");
                set_force(0, 0);
                board_reset();
            }
            if (calib == 2 && !calib_logged) {
                calib_logged = 1;
                fprintf(stderr, "ffb: drive board ready: %s, friction power left %d right %d, offset %d\n",
                        ram[0] ? "CALIBRATION FAILED (no force)" : "calibrated", ram[0x104], ram[0x106], ram[0x105]);
            }
        }
        if (motor_dir != last_dir || motor_pow != last_pow) { last_dir = motor_dir; last_pow = motor_pow; set_force(motor_dir, motor_pow); }
        Sleep(1);
    }
    return 0;
}

static void drive_cmd(uint8_t v) { cmd_latch = v; }

void ffb_init(HWND window)
{
    extern void input_update(HWND window);
    input_update(window);   /* opens the wheel */
    dpram_drive_cb = drive_cmd;
    FILE *fi = fopen("nvram/daytona_input.ini", "r");
    if (fi) {
        char line[128];
        while (fgets(line, sizeof line, fi)) { sscanf(line, "ffb_gain=%d", &gain); sscanf(line, "calib_gain=%d", &calib_gain); unsigned d; if (sscanf(line, "drive_dip=%x", &d) == 1) dip = (uint8_t)d; }
        fclose(fi);
    }
    if (!input_wheel || !input_wheel_ff) { fprintf(stderr, "ffb: no force feedback wheel; drive board not started\n"); return; }
    FILE *f = fopen("roms/epr-16488a.ic12", "rb");
    if (!f || fread(rom, 1, sizeof rom, f) != sizeof rom) { fprintf(stderr, "ffb: roms/epr-16488a.ic12 missing\n"); if (f) fclose(f); return; }
    fclose(f);
    memcpy(rom_orig, rom, sizeof rom);
    DICONSTANTFORCE cf = { 0 };
    LONG dirs[1] = { 1 };
    DWORD axes[1] = { DIJOFS_X };
    DIEFFECT e = { sizeof e, DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS };
    e.dwDuration = INFINITE; e.dwGain = DI_FFNOMINALMAX; e.dwTriggerButton = DIEB_NOTRIGGER;
    e.cAxes = 1; e.rgdwAxes = axes; e.rglDirection = dirs;
    e.cbTypeSpecificParams = sizeof cf; e.lpvTypeSpecificParams = &cf;
    HRESULT hr = IDirectInputDevice8_CreateEffect(input_wheel, &GUID_ConstantForce, &e, &eff, NULL);
    if (FAILED(hr)) { fprintf(stderr, "ffb: constant force effect not created (%08lx)\n", (unsigned long)hr); eff = NULL; return; }
    IDirectInputEffect_Start(eff, 1, 0);
    z.rd = rd; z.wr = wr; z.in = in; z.out = out;
    board_reset();
    HANDLE h = CreateThread(NULL, 0, drive_thread, NULL, 0, NULL);
    if (h) { SetThreadPriority(h, THREAD_PRIORITY_ABOVE_NORMAL); CloseHandle(h); }
    fprintf(stderr, "ffb: drive board running (DIP %02x, gain %d%%)\n", dip, gain);
    /* the cabinet's drive board calibrates when the cabinet is switched on, before the game is up: start the game
       only once it has finished (the window stays responsive; closing it quits) */
    SetWindowTextA(window, "Daytona USA - calibrating wheel, hands off");
    while (calib != 2) {
        MSG m;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); }
        Sleep(10);
    }
    SetWindowTextA(window, "Daytona USA");
}
