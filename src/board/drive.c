/* Motor Raid DX drive board (motor bike cabinet), as the DX program talks to it -- built with M2_DX only.
 * Measured from the DX program (MAME motoraiddx, epr-20213/20214):
 *   - every frame the game sends 0xFF minus the byte at 0x519490 to I/O register 4, and reads register 3
 *   - start-up network check (0x2155E0): waits for the reply 0xCE, then sends the calibrated centre; 0x2156A0 then
 *     waits for 0xCD (0x2158D0 skips the start-up when the board already answers 0xCD)
 *   - centring (0x9AA50): sends 0xA0, 0xA1, 0xD5, then reads the reply as the bike's position and accepts it within
 *     +-2 of the calibrated centre (0x519538), retrying for up to 300 frames
 *   - in play only mode values: 0xC0, 0xC1, 0xC2, 0xC3 (sent when the cabinet flag 0x518F24 is 1)
 * The board's own program is not in the ROM set, so mode meanings follow Manx TT's measured sequence:
 * 0xC2 (attract / race end) centres and locks the bike, 0xC0 / 0xC1 free it; 0xC3 is left unchanged (unknown). */
#include <stdint.h>
#include "m2io.h"
#include "../cpu/i960.h"
#include "model2.h"

extern volatile int input_bike_locked;   /* src/platform/input_win.c: the simulated bike is held centred */
static uint8_t last;                     /* last value the game sent (not inverted) */
static int centred;                      /* the game's centre value has arrived: the board answers 0xCD */
static void drive_rumble_frame(void);

void drive_command(uint8_t raw)
{
    last = (uint8_t)~raw;
    { extern volatile int m1_enable; m1_enable = rd32(&m2.cpu, 0x518f24u) == 1; }   /* Deluxe cabinet: Model 1 board on */
    if (last >= 0x6f && last <= 0x8f) centred = 1;   /* the calibrated centre (0x2155E0 clamps it to 0x6F..0x8F) */
    if (last == 0xc2) input_bike_locked = 1;
    else if (last == 0xc0 || last == 0xc1) input_bike_locked = 0;
    else if (last >= 0xa0 && last <= 0xaf) input_bike_locked = 1;   /* centring sequence: the motor holds the bike */
    drive_rumble_frame();
}

/* Force feedback as pad rumble (user's strengths). In play the game queues force values (F_E5C0) and plays one every
 * 4 frames (F_E670 / F_215BF0), so an event is a change of the command value. Names measured from the code and the
 * sounds sent with them: 0x70 wall hit, 0x4E landing, 0x51 attack impact (strong); 0x46 jump take-off, 0x21 attack
 * swing (medium); 0x50 rev step (light); 0x4A wall scrape, held until 0x20; 0x10-0x13 speed level (a 0-15% hum). */
extern volatile float input_rumble;   /* src/platform/input_win.c sends it to the pads */
static void drive_rumble_frame(void)
{
    static uint8_t prev;
    static int timer, scrape;
    static float amp, hum;
    if (last != prev) {
        float a = 0;
        switch (last) {
        case 0x70: case 0x4e: case 0x51: a = 1.0f; break;
        case 0x46: case 0x21: a = 0.6f; break;
        case 0x50: a = 0.3f; break;
        case 0x4a: scrape = 1; break;
        case 0x20: scrape = 0; break;
        case 0xc0: case 0xc2: scrape = 0; hum = 0; break;
        }
        if (last >= 0x10 && last <= 0x13) hum = 0.05f * (float)(last - 0x10);
        if (a > 0 && (timer == 0 || a >= amp)) { amp = a; timer = 9; }   /* 150 ms */
        prev = last;
    }
    float r = hum;
    if (scrape && r < 0.3f) r = 0.3f;
    if (timer > 0) { if (amp > r) r = amp; timer--; }
    input_rumble = r;
}

uint8_t drive_reply(void)
{
    /* during the centring sequence the board reports the bike's position; otherwise 0xCE (ready) until the centre
     * value has arrived, then 0xCD (F_2156A0 waits for it; 0xB4 / 0xB7 would be faults) */
    if ((last >= 0xa0 && last <= 0xaf) || last == 0xd5) return m2_inputs.analog[2];
    /* wire test (0x215780): 0xE0 + n expects the walking-zero byte ~(1 << (n & 7)) (table at 0x215720) */
    if (last >= 0xe0 && last <= 0xef) return (uint8_t)~(1u << (last & 7));
    return centred ? 0xcd : 0xce;
}
