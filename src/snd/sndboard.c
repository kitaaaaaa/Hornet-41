/* Model 2A sound board: recompiled 68000 + SCSP, run on its own thread and paced by the audio
 * queue. Memory map and wiring as MAME's model2_snd / model2_scsp; the main board talks to it
 * through the UART (src/board/model2.c) with bytes moving at the MIDI rate (31250 baud). */
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "m68k.h"
#include "scsp.h"
#include "sndboard.h"

#define SND_CPU_HZ 11289600          /* 45.1584 MHz / 4 */
#define CYCLES_PER_SAMPLE 256        /* -> 44100 Hz */
#define SAMPLES_PER_BYTE 14          /* 31250 baud, 10 bits a byte -> 3125 bytes/s */
#define CHUNK 256
#define TARGET_QUEUED (44100 * 4 * 40 / 1000)   /* ~40 ms of stereo s16 */

static M68K cpu;
static uint8_t *ram, *prog, *samples;
static SDL_AudioStream *stream;
static int16_t chunk[CHUNK * 2];
static int chunk_n;
static int64_t next_sample;
static int byte_timer;
static volatile int running;
static LARGE_INTEGER qpf, wall0;
static int64_t samples_made;
volatile double snd_main_seconds;   /* main board's emulated time; headless runs follow it */
volatile double snd_seconds;        /* sound board's emulated time (headless: the main board waits for it) */
int snd_headless, snd_started;
static FILE *wav;
static int64_t wav_samples;

/* main board <-> sound board byte queues (single producer, single consumer) */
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

/* finish the WAV dump (header written last, once the length is known) */
void snd_close_wav(void)
{
    if (!wav) return;
    uint32_t data = (uint32_t)(wav_samples * 4), riff = 36 + data, sr = 44100, br = 44100 * 4, fmt = 16;
    uint16_t pcm = 1, ch = 2, ba = 4, bits = 16;
    fseek(wav, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, wav); fwrite(&riff, 4, 1, wav); fwrite("WAVEfmt ", 1, 8, wav); fwrite(&fmt, 4, 1, wav);
    fwrite(&pcm, 2, 1, wav); fwrite(&ch, 2, 1, wav); fwrite(&sr, 4, 1, wav); fwrite(&br, 4, 1, wav);
    fwrite(&ba, 2, 1, wav); fwrite(&bits, 2, 1, wav); fwrite("data", 1, 4, wav); fwrite(&data, 4, 1, wav);
    fclose(wav);
    wav = NULL;
}
static volatile long bytes_in, bytes_out;
void snd_stats(long long *cyc, long long *smp, long *in, long *out) { *cyc = cpu.cycles; *smp = samples_made; *in = bytes_in; *out = bytes_out; }

/* ---------------- 68000 I/O ---------------- */
uint32_t snd_io_read(M68K *c, uint32_t a, int size)
{
    (void)c;
    if (a >= 0x100000 && a < 0x101000) {
        uint32_t off = (a & 0xfff) >> 1;
        if (size == 1) {
            uint16_t mask = (a & 1) ? 0x00ff : 0xff00;
            uint16_t v = scsp_read(off, mask);
            return (a & 1) ? (v & 0xff) : (v >> 8);
        }
        return scsp_read(off, 0xffff);
    }
    return 0;
}

void snd_io_write(M68K *c, uint32_t a, uint32_t v, int size)
{
    (void)c;
    if (a >= 0x100000 && a < 0x101000) {
        uint32_t off = (a & 0xfff) >> 1;
        if (size == 1) {
            if (a & 1) scsp_write(off, (uint16_t)(v & 0xff), 0x00ff);
            else scsp_write(off, (uint16_t)((v & 0xff) << 8), 0xff00);
        } else scsp_write(off, (uint16_t)v, 0xffff);
        return;
    }
    /* 0x400000: sample bank control; banking only applies to sets with more than 8 MB of samples */
}

/* ---------------- time: samples, MIDI, audio pacing ---------------- */
volatile long snd_underruns;   /* times the audio queue had run dry when topped up */
static void flush_chunk(void)
{
    if (stream) {
        if (samples_made > 44100 && SDL_GetAudioStreamQueued(stream) < chunk_n * 4) snd_underruns++;
        SDL_PutAudioStreamData(stream, chunk, chunk_n * 4);
        while (running && SDL_GetAudioStreamQueued(stream) > TARGET_QUEUED) Sleep(1);
    } else {
        /* no audio device (headless test): follow the main board's emulated time
           (M2_SOUND_FREE: run unpaced, to measure the sound board's own speed) */
        static int free_run = -1;
        if (free_run < 0) free_run = getenv("M2_SOUND_FREE") != NULL;
        if (free_run) {
            static LARGE_INTEGER last; static int64_t last_samples;
            LARGE_INTEGER now; QueryPerformanceCounter(&now);
            if (!last.QuadPart) { last = now; last_samples = samples_made; }
            double dt = (double)(now.QuadPart - last.QuadPart) / (double)qpf.QuadPart;
            if (dt >= 2.0) { fprintf(stderr, "sound speed: %.2fx real time\n", (double)(samples_made - last_samples) / 44100.0 / dt); last = now; last_samples = samples_made; }
        } else
            while (running && (double)samples_made / 44100.0 > snd_main_seconds + 0.03) Sleep(0);
    }
    if (wav) { fwrite(chunk, 4, (size_t)chunk_n, wav); wav_samples += chunk_n; }
    chunk_n = 0;
}

void snd_scheduler(M68K *c)
{
    while (c->cycles >= next_sample) {
        if (++byte_timer >= SAMPLES_PER_BYTE) {
            byte_timer = 0;
            if (q_to_snd_r != q_to_snd_w) {
                uint8_t b = q_to_snd[q_to_snd_r & 255];
                MemoryBarrier();
                InterlockedExchange(&q_to_snd_r, (q_to_snd_r + 1) & 255);
                scsp_midi_in(b);
#if defined(M2_DX) && !defined(SND_MANX)
                { extern void m1_rx(uint8_t b); m1_rx(b); }   /* Deluxe: the Model 1 sound board hears the same line */
#endif
                bytes_in++;
            }
            int o = scsp_midi_out();
            if (o >= 0 && ((q_to_main_w + 1) & 255) != q_to_main_r) {
                q_to_main[q_to_main_w & 255] = (uint8_t)o;
                bytes_out++;
                MemoryBarrier();
                InterlockedExchange(&q_to_main_w, (q_to_main_w + 1) & 255);
            }
        }
        scsp_sample(&chunk[chunk_n * 2], &chunk[chunk_n * 2 + 1]);
#if defined(M2_DX) && !defined(SND_MANX)
        { extern void m1_mix(int32_t *l, int32_t *r); extern volatile int m1_enable; int32_t ml, mr; m1_mix(&ml, &mr);
          if (m1_enable) for (int k = 0; k < 2; k++) {
              int32_t v = chunk[chunk_n * 2 + k] + (k ? mr : ml);
              chunk[chunk_n * 2 + k] = (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
          } }
#endif
        samples_made++;
        snd_seconds = (double)samples_made / 44100.0;
        if (++chunk_n == CHUNK) flush_chunk();
        next_sample += CYCLES_PER_SAMPLE;
    }
    int level = 0;
    for (int l = 7; l > 0; l--) if (scsp_irq_lines & (1u << l)) { level = l; break; }
    c->irq_level = level;
    c->next_event = next_sample;
}

/* ---------------- setup ---------------- */
static uint8_t *load_swapped(const char *dir, const char *name, uint8_t *dst, size_t size)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb");
    if (!f) { fprintf(stderr, "sound: missing ROM %s\n", p); return NULL; }
    size_t n = fread(dst, 1, size, f);
    fclose(f);
    for (size_t i = 0; i + 1 < n; i += 2) { uint8_t t = dst[i]; dst[i] = dst[i + 1]; dst[i + 1] = t; }   /* ROM_LOAD16_WORD_SWAP */
    return dst;
}

static void map(uint32_t lo, uint32_t size, uint8_t *mem, int writable)
{
    for (uint32_t a = lo; a < lo + size; a += 0x10000) {
        cpu.page[a >> 16] = mem + (a - lo);
        cpu.wpage[a >> 16] = writable ? mem + (a - lo) : NULL;
    }
}

static DWORD WINAPI snd_thread(LPVOID arg)
{
    (void)arg;
    m68k_run(&cpu);   /* never returns */
    return 0;
}

/* This file is built twice: as Motor Raid's sound board, and with SND_MANX (plus snd_manx_names.h, which renames
 * every global) as a second board running Manx TT's sound program, used for music (src/snd/music.c). */
#ifdef SND_MANX
#define SND_PROG "epr-18924a.30"   /* 256 KB; the rest of the 512 KB window stays zero, as in MAME's region */
#define SND_SAMPLES { "mpr-18763.31", "mpr-18764.32", "mpr-18765.36", "mpr-18766.37" }
#define SND_WAV_ENV "M2_WAV_MUSIC"
#elif defined(M2_MANX)
#define SND_PROG "epr-18924a.30"   /* Manx TT: its own program and samples (rom folder roms/manxtt) */
#define SND_SAMPLES { "mpr-18763.31", "mpr-18764.32", "mpr-18765.36", "mpr-18766.37" }
#define SND_WAV_ENV "M2_WAV"
#elif defined(M2_DX)
#define SND_PROG "epr-20222.30"   /* Motor Raid DX's sound program; samples shared with the Twin set */
#define SND_SAMPLES { "mpr-20030.31", "mpr-20031.32", "mpr-20032.36", "mpr-20033.37" }
#define SND_WAV_ENV "M2_WAV"
#else
#define SND_PROG "epr-20029.30"
#define SND_SAMPLES { "mpr-20030.31", "mpr-20031.32", "mpr-20032.36", "mpr-20033.37" }
#define SND_WAV_ENV "M2_WAV"
#endif

int snd_start(const char *romdir, int with_audio)
{
    ram = calloc(1, 0x80000);
    prog = calloc(1, 0x80000);
    samples = calloc(1, 0x800000);
    if (!load_swapped(romdir, SND_PROG, prog, 0x80000)) return 0;
    static const char *sroms[4] = SND_SAMPLES;
    for (int i = 0; i < 4; i++) if (!load_swapped(romdir, sroms[i], samples + i * 0x200000, 0x200000)) return 0;
    memcpy(ram, prog, 16);   /* MAME reset_model2_scsp: the vector table is copied into RAM */
    map(0x000000, 0x80000, ram, 1);
    map(0x600000, 0x80000, prog, 0);
    map(0x800000, 0x200000, samples, 0);
    map(0xa00000, 0x400000, samples + 0x200000, 0);
    map(0xe00000, 0x200000, samples + 0x600000, 0);
    scsp_init(ram);
    m68k_reset(&cpu);
    next_sample = CYCLES_PER_SAMPLE;

    timeBeginPeriod(1);   /* 1 ms sleeps, so the audio queue is topped up evenly */
    if (with_audio && SDL_Init(SDL_INIT_AUDIO)) {
        SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, 44100 };
        stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
        if (stream) SDL_ResumeAudioStreamDevice(stream);
        else fprintf(stderr, "sound: no audio device (%s); running silent\n", SDL_GetError());
    } else if (with_audio) fprintf(stderr, "sound: SDL audio init failed (%s); running silent\n", SDL_GetError());
    QueryPerformanceFrequency(&qpf);
    QueryPerformanceCounter(&wall0);
    const char *wp = getenv(SND_WAV_ENV);
    if (wp && (wav = fopen(wp, "wb")) != NULL) { static const uint8_t hdr[44] = { 0 }; fwrite(hdr, 1, 44, wav); }
    snd_headless = !stream;
    running = 1;
    HANDLE h = CreateThread(NULL, 1 << 20, snd_thread, NULL, 0, NULL);
    if (!h) { fprintf(stderr, "sound: cannot start thread\n"); return 0; }
#if defined(M2_DX) && !defined(SND_MANX)
    {   /* the Model 1 board runs Manx TT's Deluxe sound program; Motor Raid DX takes it from roms/manxtt and plays
         * Motor Raid's own engine loop on it (src/snd/m1board.c) */
        extern int m1_start(const char *dir, const char *engine_dir);
#ifdef M2_MANX
        int ok = m1_start(romdir, NULL);
#else
        char mdir[512]; snprintf(mdir, sizeof mdir, "%s/manxtt", romdir);
        int ok = m1_start(mdir, romdir);
#endif
        if (!ok) fprintf(stderr, "Model 1 sound board did not start\n");
    }
#endif
    snd_started = 1;
    CloseHandle(h);
    return 1;
}
