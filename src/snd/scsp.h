/* Yamaha YMF292-F (SCSP), C port of MAME's scsp_device and SCSPDSP (BSD-3-Clause, see scsp.c). */
#ifndef SCSP_H
#define SCSP_H
#include <stdint.h>

void     scsp_init(uint8_t *ram /* 512 KB, big-endian */);
uint16_t scsp_read(uint32_t offset_words, uint16_t mem_mask);
void     scsp_write(uint32_t offset_words, uint16_t data, uint16_t mem_mask);
/* one 44.1 kHz output sample (also ticks the timers) */
void     scsp_sample(int16_t *l, int16_t *r);
/* MIDI: a byte arriving at the input (from the main board's UART) */
void     scsp_midi_in(uint8_t b);
/* MIDI: next byte the SCSP has finished sending, or -1 */
int      scsp_midi_out(void);
/* interrupt levels currently asserted towards the 68000 (bit n = level n) */
extern uint32_t scsp_irq_lines;

#endif
