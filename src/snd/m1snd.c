/* Daytona USA sound: the Model 1 sound board (MAME segam1audio, BSD-3-Clause, R. Belmont) as the game's only
 * sound board: 68000 at 10 MHz, i8251 UART at 0xc20000 (RxRDY -> IRQ 2), MultiPCM 1/2 at 0xc40000/0xc60000 with
 * 1 MB banks at 0xc50000/0xc70000, YM3438 at 0xd00000, RAM 0xf00000. Daytona ROMs (MAME daytona): program
 * epr-16720.7 / epr-16721.8, MultiPCM 1 samples mpr-16491.32 / mpr-16492.33, MultiPCM 2 mpr-16493.4 / mpr-16494.5.
 * Implements the sndboard.h link: bytes from the main board's UART arrive at the MIDI rate; bytes the 68000 sends
 * go back to the main board (MAME: m1audio rxd_handler -> main uart write_rxd). Paced by the SDL audio queue. */
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "m68k.h"
#include "multipcm.h"
#include "sndboard.h"

#define CPU_HZ 10000000
#define OUT_RATE 44100
#define SAMPLES_PER_BYTE 14          /* 31250 baud, 10 bits a byte */
#define CHUNK 256
#define TARGET_QUEUED (OUT_RATE * 4 * 40 / 1000)

uint32_t ym_init(uint32_t clock);
void ym_write(uint32_t offset, uint8_t data);
uint8_t ym_read(uint32_t offset);
void ym_sample(int32_t *l, int32_t *r);

static M68K cpu;
static uint8_t *rom, *ram, *pcm1, *pcm2;
static MultiPCM mpcm1, mpcm2;
static SDL_AudioStream *stream;
static int16_t chunk[CHUNK * 2];
static int chunk_n, byte_timer, rx_full;
static uint8_t rx_data;
static int64_t next_sample, frac, samples_made;
static double ym_rate, ym_pos;
static int32_t ym_prev[2], ym_cur[2];
static volatile int running;
volatile double snd_main_seconds, snd_seconds;
int snd_headless, snd_started;
static FILE *wav;
static int64_t wav_samples;

static volatile uint8_t q_to_snd[256], q_to_main[256];
static volatile LONG q_to_snd_w, q_to_snd_r, q_to_main_w, q_to_main_r;
int snd_queue_to_snd_space(void) { return (int)(256 - 1 - ((q_to_snd_w - q_to_snd_r) & 255)); }
int snd_queue_to_snd_count(void) { return (int)((q_to_snd_w - q_to_snd_r) & 255); }
void snd_send_byte(uint8_t b)
{
    if (snd_queue_to_snd_space() <= 0) return;
    q_to_snd[q_to_snd_w & 255] = b;
    MemoryBarrier();
    InterlockedExchange(&q_to_snd_w, (q_to_snd_w + 1) & 255);
}
int snd_recv_byte(void)
{
    if (q_to_main_r == q_to_main_w) return -1;
    int b = q_to_main[q_to_main_r & 255];
    MemoryBarrier();
    InterlockedExchange(&q_to_main_r, (q_to_main_r + 1) & 255);
    return b;
}
int snd_recv_pending(void) { return q_to_main_r != q_to_main_w; }
static void to_main(uint8_t b)
{
    if (((q_to_main_w + 1) & 255) == (q_to_main_r & 255)) return;
    q_to_main[q_to_main_w & 255] = b;
    MemoryBarrier();
    InterlockedExchange(&q_to_main_w, (q_to_main_w + 1) & 255);
}
void snd_close_wav(void)
{
    if (!wav) return;
    uint32_t data = (uint32_t)(wav_samples * 4), riff = 36 + data, sr = OUT_RATE, br = OUT_RATE * 4, fmt = 16;
    uint16_t pcm = 1, ch = 2, ba = 4, bits = 16;
    fseek(wav, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, wav); fwrite(&riff, 4, 1, wav); fwrite("WAVEfmt ", 1, 8, wav); fwrite(&fmt, 4, 1, wav);
    fwrite(&pcm, 2, 1, wav); fwrite(&ch, 2, 1, wav); fwrite(&sr, 4, 1, wav); fwrite(&br, 4, 1, wav);
    fwrite(&ba, 2, 1, wav); fwrite(&bits, 2, 1, wav); fwrite("data", 1, 4, wav); fwrite(&data, 4, 1, wav);
    fclose(wav);
    wav = NULL;
}

uint32_t snd_io_read(M68K *c, uint32_t a, int size)
{
    (void)c; (void)size;
    if (a >= 0xc20000 && a < 0xc20004) {
        if ((a & 2) == 0) { rx_full = 0; return rx_data; }
        return 0x05 | (rx_full ? 0x02 : 0) | 0x80;   /* TxRDY, TxEMPTY, RxRDY, DSR */
    }
    if (a >= 0xd00000 && a < 0xd00008) return ym_read((a - 0xd00000) >> 1);
    return 0;
}

void snd_io_write(M68K *c, uint32_t a, uint32_t v, int size)
{
    (void)c; (void)size;
    if (a >= 0xc20000 && a < 0xc20002) { to_main((uint8_t)v); return; }   /* UART transmit -> main board */
    if (a >= 0xc40000 && a < 0xc40008) { multipcm_write(&mpcm1, (int)((a - 0xc40000) >> 1), (uint8_t)v); return; }
    if (a >= 0xc60000 && a < 0xc60008) { multipcm_write(&mpcm2, (int)((a - 0xc60000) >> 1), (uint8_t)v); return; }
    if (a >= 0xc50000 && a < 0xc50002) { mpcm1.bank = (int)(v & 3); return; }
    if (a >= 0xc70000 && a < 0xc70002) { mpcm2.bank = (int)(v & 3); return; }
    if (a >= 0xd00000 && a < 0xd00008) { ym_write((a - 0xd00000) >> 1, (uint8_t)v); return; }
}

static int16_t clamp16(int32_t v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

static void flush_chunk(void)
{
    if (stream) {
        SDL_PutAudioStreamData(stream, chunk, chunk_n * 4);
        while (running && SDL_GetAudioStreamQueued(stream) > TARGET_QUEUED) Sleep(1);
    } else
        while (running && (double)samples_made / OUT_RATE > snd_main_seconds + 0.03) Sleep(0);
    if (wav) { fwrite(chunk, 4, (size_t)chunk_n, wav); wav_samples += chunk_n; }
    chunk_n = 0;
}

void snd_scheduler(M68K *c)
{
    while (c->cycles >= next_sample) {
        if (++byte_timer >= SAMPLES_PER_BYTE) {   /* the next byte on the line, once the last one was read */
            byte_timer = 0;
            if (!rx_full && q_to_snd_r != q_to_snd_w) {
                rx_data = q_to_snd[q_to_snd_r & 255];
                rx_full = 1;
                MemoryBarrier();
                InterlockedExchange(&q_to_snd_r, (q_to_snd_r + 1) & 255);
            }
        }
        int32_t l1, r1, l2, r2;
        multipcm_sample(&mpcm1, &l1, &r1);
        multipcm_sample(&mpcm2, &l2, &r2);
        ym_pos += ym_rate;
        while (ym_pos >= 1.0) { ym_prev[0] = ym_cur[0]; ym_prev[1] = ym_cur[1]; ym_sample(&ym_cur[0], &ym_cur[1]); ym_pos -= 1.0; }
        double yl = ym_prev[0] + (ym_cur[0] - ym_prev[0]) * ym_pos, yr = ym_prev[1] + (ym_cur[1] - ym_prev[1]) * ym_pos;
        /* MAME segam1audio routes: MultiPCM 1 and 2 at 0.5 each, YM3438 at 0.3 */
        chunk[chunk_n * 2] = clamp16((int32_t)(0.5 * l1 + 0.5 * l2 + 0.3 * yl));
        chunk[chunk_n * 2 + 1] = clamp16((int32_t)(0.5 * r1 + 0.5 * r2 + 0.3 * yr));
        samples_made++;
        snd_seconds = (double)samples_made / OUT_RATE;
        if (++chunk_n == CHUNK) flush_chunk();
        frac += CPU_HZ;
        next_sample += frac / OUT_RATE;
        frac %= OUT_RATE;
    }
    c->irq_level = rx_full ? 2 : 0;
    c->next_event = next_sample;
}

static void map(uint32_t lo, uint32_t size, uint8_t *mem, int writable)
{
    for (uint32_t a = lo; a < lo + size; a += 0x10000) {
        cpu.page[a >> 16] = mem + (a - lo);
        cpu.wpage[a >> 16] = writable ? mem + (a - lo) : NULL;
    }
}

static int load(const char *dir, const char *name, uint8_t *dst, size_t size, int swap)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb");
    if (!f) { fprintf(stderr, "sound: missing ROM %s\n", p); return 0; }
    size_t n = fread(dst, 1, size, f);
    fclose(f);
    if (swap) for (size_t i = 0; i + 1 < n; i += 2) { uint8_t t = dst[i]; dst[i] = dst[i + 1]; dst[i + 1] = t; }
    return 1;
}

static DWORD WINAPI snd_thread(LPVOID arg) { (void)arg; m68k_run(&cpu); return 0; }

int snd_start(const char *romdir, int with_audio)
{
    rom = calloc(1, 0x40000); ram = calloc(1, 0x10000);
    pcm1 = calloc(1, 0x400000); pcm2 = calloc(1, 0x400000);
    if (!load(romdir, "epr-16720.7", rom, 0x20000, 1) || !load(romdir, "epr-16721.8", rom + 0x20000, 0x20000, 1) ||
        !load(romdir, "mpr-16491.32", pcm1, 0x200000, 0) || !load(romdir, "mpr-16492.33", pcm1 + 0x200000, 0x200000, 0) ||
        !load(romdir, "mpr-16493.4", pcm2, 0x200000, 0) || !load(romdir, "mpr-16494.5", pcm2 + 0x200000, 0x200000, 0))
        return 0;
    map(0x000000, 0x40000, rom, 0);
    map(0x080000, 0x20000, rom + 0x20000, 0);
    map(0xf00000, 0x10000, ram, 1);
    multipcm_init(&mpcm1, pcm1, (float)OUT_RATE);
    multipcm_init(&mpcm2, pcm2, (float)OUT_RATE);
    ym_rate = (double)ym_init(8000000) / OUT_RATE;
    m68k_reset(&cpu);
    next_sample = CPU_HZ / OUT_RATE;
    timeBeginPeriod(1);
    if (with_audio && SDL_Init(SDL_INIT_AUDIO)) {
        SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, OUT_RATE };
        stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
        if (stream) SDL_ResumeAudioStreamDevice(stream);
        else fprintf(stderr, "sound: no audio device (%s); running silent\n", SDL_GetError());
    }
    const char *wp = getenv("M2_WAV");
    if (wp && (wav = fopen(wp, "wb")) != NULL) { static const uint8_t hdr[44] = { 0 }; fwrite(hdr, 1, 44, wav); }
    snd_headless = !stream;
    running = 1;
    HANDLE h = CreateThread(NULL, 1 << 20, snd_thread, NULL, 0, NULL);
    if (!h) return 0;
    CloseHandle(h);
    snd_started = 1;
    return 1;
}
void snd_stats(long long *cyc, long long *smp, long *in, long *out) { *cyc = cpu.cycles; *smp = samples_made; *in = 0; *out = 0; }
