/* Sega Model 1 I/O board (837-10539 on Daytona) as the i960 sees it: a 2 KB MB8421 dual-port RAM at 0x1c00000
 * (MAME model2o_mem, umask 0x00ff00ff: byte i at 0x1c00000 + 2i). The board's Z80 program (epr-14869c) is not in
 * this ROM set, so its side is done here from what Daytona's own code reads and writes (traced from the program):
 *   bytes 0-7   analog channels (0 steering, 1 accelerator, 2 brake: MAME daytona an_callback 0-2)
 *   byte 8, 9, 10  IN0, IN1, IN2 (gear bits IN1 4-6 read at 0x10830, VR buttons mask 0x100e0 at 0x98d4)
 *   byte 14     a fourth port, high byte of the 16-bit button word at 0x1d8f0 (nothing wired: 0xff)
 *   byte 15     lamp outputs (game keeps the low nibble); byte 17 drive board command (one queued byte per frame,
 *               0x1c4a8); byte 18 drive board enable
 *   byte 32     command: game writes it when it reads 0 (vblank 0x1d764: 1 = refresh), 3 = EEPROM -> bytes 0x100-0x17f
 *               (0x28d40), 2 = bytes 0x100-0x17f -> EEPROM (0x28e00); the board clears it when done
 *   byte 33     status: the game waits for 0x40 before and after EEPROM transfers
 * EEPROM: the board's 93C45, 128 bytes, kept in a file. */
#include <stdio.h>
#include <string.h>
#include "dpram.h"
#include "model2.h"

static uint8_t ram[0x800];
static uint8_t eeprom[128];
static const char *eeprom_file;
void (*dpram_drive_cb)(uint8_t cmd);
uint8_t dpram_lamps;

void dpram_init(const char *eeprom_path)
{
    memset(ram, 0, sizeof ram);
    memset(eeprom, 0xff, sizeof eeprom);
    eeprom_file = eeprom_path;
    if (eeprom_path) {
        FILE *f = fopen(eeprom_path, "rb");
        if (f) { fread(eeprom, 1, sizeof eeprom, f); fclose(f); }
        else {   /* first run: the game's own factory settings (program 0x39d60, written by 0x28934 when the EEPROM is
                  * blank) with byte 0x0b, link mode (0x5fe588), 0 = standalone instead of the factory 1, which waits
                  * for a link partner at "NETWORK CHECKING"; checksum as the game's 0x292d8: CRC-16, table at
                  * program 0x39de0, over bytes 0x0a-0x7f, stored little-endian at byte 8 */
            memcpy(eeprom, m2.prog + 0x39d60, sizeof eeprom);
            eeprom[0x0b] = 0;
            eeprom[0x7c] = 1;   /* write counter, as the game's own save (0x28e00) leaves it after its first write */
            uint16_t crc = 0;
            for (int i = 0x0a; i < 0x80; i++) {
                uint16_t t; memcpy(&t, m2.prog + 0x39de0 + 2 * ((eeprom[i] ^ (crc >> 8)) & 0xff), 2);
                crc = (uint16_t)((crc << 8) ^ t);
            }
            eeprom[8] = (uint8_t)crc; eeprom[9] = (uint8_t)(crc >> 8);
            if ((f = fopen(eeprom_path, "wb")) != NULL) { fwrite(eeprom, 1, sizeof eeprom, f); fclose(f); }
        }
    }
    ram[0x21] = 0x40;
    M2Inputs d = { 0xff, 0xff, 0xff, 0xff, { 0x80, 0x20, 0x20, 0, 0, 0, 0, 0 } };   /* MAME daytona port defaults */
    m2_inputs = d;
}

uint8_t dpram_read(uint32_t i)
{
    i &= 0x7ff;
    if (i < 8) return m2_inputs.analog[i];
    if (i == 8) return m2_inputs.in0;
    if (i == 9) return m2_inputs.in1;
    if (i == 10) return m2_inputs.in2;
    if (i == 14) return 0xff;
    return ram[i];
}

void dpram_write(uint32_t i, uint8_t v)
{
    i &= 0x7ff;
    ram[i] = v;
    if (i == 15) dpram_lamps = v;
    else if (i == 17) {
        static int last = -1, logged;   /* diagnostic: the game's drive board commands as they change */
        if (v != last && logged < 200) { logged++; fprintf(stderr, "drive cmd %02x (frame %llu)\n", v, (unsigned long long)m2.frame); }
        last = v;
        if (dpram_drive_cb) dpram_drive_cb(v);
    }
    else if (i == 0x20) {
        if (v == 3) memcpy(ram + 0x100, eeprom, sizeof eeprom);
        else if (v == 2) {
            memcpy(eeprom, ram + 0x100, sizeof eeprom);
            if (eeprom_file) { FILE *f = fopen(eeprom_file, "wb"); if (f) { fwrite(eeprom, 1, sizeof eeprom, f); fclose(f); } }
        }
        ram[0x21] = 0x40;
        ram[0x20] = 0;   /* done */
    }
}
