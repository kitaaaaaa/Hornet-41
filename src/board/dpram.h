#ifndef DPRAM_H
#define DPRAM_H
#include <stdint.h>
#include "m2io.h"   /* M2Inputs: analog 0 steering (0x80 centre), 1 accelerator, 2 brake; in0/in1/in2 active low */

void    dpram_init(const char *eeprom_path);   /* NULL = blank EEPROM, not saved */
uint8_t dpram_read(uint32_t i);    /* byte i of the 2 KB dual-port RAM */
void    dpram_write(uint32_t i, uint8_t v);
extern void (*dpram_drive_cb)(uint8_t cmd);   /* drive board command byte (byte 0x11), set by the force feedback */
extern uint8_t dpram_lamps;                    /* lamp byte (byte 0x0f) */
#endif
