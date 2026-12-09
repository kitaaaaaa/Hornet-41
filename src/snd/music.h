/* Music replacement: Motor Raid's song commands go to a second sound board running Manx TT's sound program. */
#ifndef MUSIC_H
#define MUSIC_H
#include <stdint.h>

#define MUSIC_SONGS 0x20       /* Motor Raid song numbers 00-1F (the game uses 00-11) */
#define MUSIC_SILENT (-1)      /* map entry: no music for that song */
extern int music_manx;         /* setting: 1 = play Manx TT songs instead of Motor Raid's (port ini manx_music) */
extern int music_map[MUSIC_SONGS];   /* Motor Raid song -> Manx TT song 00-19, or MUSIC_SILENT (port ini music_map) */

void music_parse_map(const char *s);            /* "00:19,01:04,02:xx,..." (hex) */
void music_format_map(char *out, int size);     /* the same form, for saving */
/* start the Manx TT sound board if music_manx is set and its ROMs are in <romdir>/manxtt; returns 1 if running */
int  music_start(const char *romdir, int with_audio);
int  music_active(void);
/* every byte the main board sends to the sound board goes through here */
void music_byte(uint8_t b);
/* the main board's emulated time, for the Manx TT board when it runs without an audio device */
void music_time(double seconds);

#endif
