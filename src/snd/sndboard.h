#ifndef SNDBOARD_H
#define SNDBOARD_H
#include <stdint.h>

int  snd_start(const char *romdir, int with_audio);   /* loads ROMs, starts the sound thread */
/* byte link to the main board's UART */
void snd_send_byte(uint8_t b);
int  snd_queue_to_snd_space(void);
int  snd_queue_to_snd_count(void);
int  snd_recv_byte(void);          /* -1 if none */
int  snd_recv_pending(void);
void snd_close_wav(void);         /* finish the M2_WAV recording */

#endif
