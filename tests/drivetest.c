#include <math.h>
#include <stdlib.h>
/* Drive board check without a wheel: runs src/platform/ffb.c's board on a simulated wheel (inertia, friction,
 * motor torque from the board's power), prints the calibration result and the motor output for some commands.
 * build: see tools/build.py? (manual) clang tests/drivetest.c src/cpu/z80.c -Isrc -ldinput8 -ldxguid -lole32 -lwinmm */
#include "../src/platform/ffb.c"
LPDIRECTINPUTDEVICE8 input_wheel; int input_wheel_ff; volatile float input_wheel_pos; CRITICAL_SECTION input_wheel_lock;
void input_wheel_poll(void) {}
void (*dpram_drive_cb)(uint8_t);
void input_update(HWND w) { (void)w; }

static double pos, vel;
static void tick(int sign)
{
    board_tick();
    double dt = 1 / 976.5625, torque = (motor_dir == 1 ? -1 : motor_dir == 2 ? 1 : 0) * motor_pow / 63.0 * sign;
    double acc = torque * 40 - vel * 6;               /* 40 /s^2 at full power, viscous friction */
    if (fabs(vel) < 1e-3 && fabs(torque) < 0.05) acc = 0, vel = 0;   /* stiction below 5% power */
    vel += acc * dt; pos += vel * dt;
    if (pos > 1) pos = 1, vel = 0; if (pos < -1) pos = -1, vel = 0;
    input_wheel_pos = (float)pos;
}
int main(int argc, char **argv)
{
    int sign = argc > 1 ? atoi(argv[1]) : 1;   /* -1: a wheel whose force sign is reversed */
    FILE *f = fopen("roms/epr-16488a.ic12", "rb"); fread(rom, 1, sizeof rom, f); fclose(f);
    z.rd = rd; z.wr = wr; z.in = in; z.out = out;
    board_reset();
    int t;
    for (t = 0; t < 976 * 90 && calib != 2; t++) {
        tick(flip ? -sign : sign);
        if (calib == 1 && motor_dir == 1 && wheel_adc() >= calib_adc + 0x18) { flip = !flip; printf("flip at %.2f s\n", t / 976.56); board_reset(); }
        if (t % 976 == 0) printf("t %5.1f s pos %+.3f adc %02x motor %d/%2d\n", t / 976.56, pos, wheel_adc(), motor_dir, motor_pow);
    }
    printf("ready after %.1f s: e000 %d e104 %d e106 %d e105 %d e122 %02x flip %d\n", t / 976.56, ram[0], ram[0x104], ram[0x106], ram[0x105], ram[0x122], flip);
    static const uint8_t cmds[] = { 0x00, 0x0a, 0x38, 0x3f, 0x30, 0x40, 0x47, 0x50, 0x57, 0x60, 0x67, 0x20, 0x10 };
    for (int i = 0; i < (int)sizeof cmds; i++) {
        cmd_latch = cmds[i];
        if (cmds[i] >= 0x10 && cmds[i] < 0x70) { cmd_latch = 0x0a; for (int k = 0; k < 10; k++) tick(flip ? -sign : sign); cmd_latch = cmds[i]; }
        pos = 0.3; vel = 0;
        for (int k = 0; k < 488; k++) tick(flip ? -sign : sign);
        printf("cmd %02x (wheel started at +0.3): after 0.5 s pos %+.3f motor %d/%2d\n", cmds[i], pos, motor_dir, motor_pow);
    }
    return 0;
}
