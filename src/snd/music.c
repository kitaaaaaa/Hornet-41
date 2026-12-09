/* Music replacement. Both games' sound drivers take 3-byte commands over the UART (status byte, two data
 * bytes) and behave the same way (measured on both boards, 2026-11-28):
 *   A0 10 nn  start song nn (Motor Raid 00-11, Manx TT 00-19); an unused number does not stop the current song
 *   A0 00 01  stop the sound
 *   A0 01 nn  master volume (00 silent .. 7F)
 * With the Manx TT music on, every song command goes to the Manx TT board (through music_map) and none to
 * Motor Raid's board, which then never starts music and keeps its effects and voices. Stop and volume commands
 * go to both boards; everything else only to Motor Raid's board. */
#include <stdio.h>
#include <string.h>
#include "music.h"
#include "sndboard.h"

int music_manx;
int music_map[MUSIC_SONGS];

/* the Manx TT board (sndboard.c built with snd_manx_names.h) */
#ifdef NO_MANX   /* built without Manx TT's ROMs (tools/build.py): no second board, Motor Raid's own music */
static int manx_snd_start(const char *romdir, int with_audio) { (void)romdir; (void)with_audio; return 0; }
static void manx_snd_send_byte(uint8_t b) { (void)b; }
static volatile double manx_snd_main_seconds;
#else
int  manx_snd_start(const char *romdir, int with_audio);
void manx_snd_send_byte(uint8_t b);
extern volatile double manx_snd_main_seconds;
#endif

static int active;
static uint8_t msg[3];
static int msg_n;

static int map_init_done;
static void map_defaults(void)
{
    if (map_init_done) return;
    map_init_done = 1;
    for (int i = 0; i < MUSIC_SONGS; i++) music_map[i] = MUSIC_SILENT;
    /* built-in map: the user's picks (title 00, coin/select 04, Junos 18 via song 12, Yendas 11, Ido 05, Reef8 17,
     * Bowel 16, SEGAL 00); the port ini's music_map replaces it */
    static const int picks[][2] = { { 0x00, 0x00 }, { 0x01, 0x04 }, { 0x03, 0x16 }, { 0x04, 0x11 }, { 0x08, 0x05 },
                                    { 0x09, 0x17 }, { 0x0b, 0x00 }, { 0x12, 0x18 } };
    for (int i = 0; i < (int)(sizeof picks / sizeof picks[0]); i++) music_map[picks[i][0]] = picks[i][1];
}

void music_parse_map(const char *s)
{
    map_defaults();
    while (*s) {
        unsigned a, b;
        char x[3] = { 0 };
        int n = 0;
        if (sscanf(s, "%2x:%2x%n", &a, &b, &n) == 2 && n > 0) { if (a < MUSIC_SONGS) music_map[a] = (int)b; }
        else if (sscanf(s, "%2x:%2[xX]%n", &a, x, &n) == 2 && n > 0) { if (a < MUSIC_SONGS) music_map[a] = MUSIC_SILENT; }
        else break;
        s += n;
        while (*s == ',' || *s == ' ') s++;
        if (*s == '\n' || *s == '\r') break;
    }
}

void music_format_map(char *out, int size)
{
    map_defaults();
    int n = 0;
    out[0] = 0;
    for (int i = 0; i < 0x13 && n < size - 8; i++)   /* 00-11, and 12 (Junos, main_win.c) */
        n += music_map[i] == MUSIC_SILENT ? snprintf(out + n, (size_t)(size - n), "%s%02X:xx", i ? "," : "", i)
                                          : snprintf(out + n, (size_t)(size - n), "%s%02X:%02X", i ? "," : "", i, music_map[i]);
}

int music_start(const char *romdir, int with_audio)
{
    map_defaults();
    if (!music_manx) return 0;
    char dir[512];
    snprintf(dir, sizeof dir, "%s/manxtt", romdir);
    if (!manx_snd_start(dir, with_audio)) {
        fprintf(stderr, "music: Manx TT sound ROMs not found in %s; playing Motor Raid's music\n", dir);
        return 0;
    }
    active = 1;
    return 1;
}

int music_active(void) { return active; }

void music_time(double seconds)
{
    if (active) manx_snd_main_seconds = seconds;
}

static void to_both(const uint8_t *m, int n)
{
    for (int i = 0; i < n; i++) { snd_send_byte(m[i]); manx_snd_send_byte(m[i]); }
}

void music_byte(uint8_t b)
{
    if (!active) { snd_send_byte(b); return; }
    if (b & 0x80) {
        if (msg_n) for (int i = 0; i < msg_n; i++) snd_send_byte(msg[i]);   /* an unfinished message: pass it on */
        msg_n = 0;
        if (b < 0xa0 || b > 0xaf) { to_both(&b, 1); return; }   /* single status bytes (FF at start-up) */
    } else if (msg_n == 0) { snd_send_byte(b); return; }
    msg[msg_n++] = b;
    if (msg_n < 3) return;
    msg_n = 0;
    if (msg[0] == 0xa0 && msg[1] == 0x10) {   /* song */
        int to = msg[2] < MUSIC_SONGS ? music_map[msg[2]] : MUSIC_SILENT;
        uint8_t m[3] = { 0xa0, 0x00, 0x01 };   /* silent: stop the Manx TT board */
        if (to != MUSIC_SILENT) { m[1] = 0x10; m[2] = (uint8_t)to; }
        for (int i = 0; i < 3; i++) manx_snd_send_byte(m[i]);    } else if (msg[0] == 0xa0 && (msg[1] == 0x00 || msg[1] == 0x01)) to_both(msg, 3);   /* stop, volume */
    else for (int i = 0; i < 3; i++) snd_send_byte(msg[i]);
}
