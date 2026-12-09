#ifndef M2IO_H
#define M2IO_H
#include <stdint.h>

/* Inputs as the I/O chip sees them: active-low buttons, analog 0 = throttle, 1 = brake, 2 = bank (0x80 centre) */
typedef struct M2Inputs {
    uint8_t in0, in1, in2, sw;
    uint8_t analog[8];
} M2Inputs;
extern M2Inputs m2_inputs;

void    m2io_init(const char *eeprom_path);   /* NULL = blank EEPROM, not saved */
uint8_t m2io_read(int reg);
void    m2io_write(int reg, uint8_t v);
uint8_t *m2io_eeprom(void);        /* the 93C46 contents, 128 bytes (file layout) */
void    m2io_eeprom_save(void);   /* write them to the EEPROM file */

#endif
