/* Deluxe builds without Manx TT's ROMs: no Model 1 sound board (src/snd/m1board.c needs Manx TT's epr-18742.7
 * and mpr-18743.32). Motor Raid DX then plays its engine on the main board (tools/build.py: --dx-twin-engine). */
#include <stdint.h>

volatile int m1_enable;
int m1_started;
void m1_set_volume(int percent) { (void)percent; }
void m1_rx(uint8_t b) { (void)b; }
void m1_mix(int32_t *l, int32_t *r) { *l = *r = 0; }
int m1_start(const char *dir, const char *engine_dir) { (void)dir; (void)engine_dir; return 0; }
