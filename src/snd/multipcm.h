/* Yamaha YMW-258-F "MultiPCM": C port of MAME's gew.cpp/multipcm.cpp (BSD-3-Clause, Miguel Angel Horna). */
#ifndef M1_MULTIPCM_H
#define M1_MULTIPCM_H
#include <stdint.h>

typedef struct {
    uint32_t start, loop, end;
    uint8_t attack_reg, decay1_reg, decay2_reg, decay_level, release_reg, key_rate_scale;
    uint8_t lfo_vibrato_reg, lfo_amplitude_reg, format;
} MPCMSample;

typedef struct {
    int32_t volume;
    int state;
    int32_t attack_rate, decay1_rate, decay2_rate, release_rate, decay_level;
} MPCMEnv;

typedef struct {
    uint16_t phase;
    uint32_t phase_step;
    const int32_t *table, *scale;
} MPCMLfo;

typedef struct {
    uint8_t regs[11];
    int playing;
    MPCMSample sample;
    uint32_t offset;
    uint8_t octave;
    uint16_t pitch;
    uint32_t step, pan, total_level, dest_total_level;
    int32_t total_level_step, prev_sample;
    MPCMEnv eg;
    uint8_t lfo_frequency, vibrato, tremolo;
    MPCMLfo pitch_lfo, amplitude_lfo;
    float swap_scale;   /* rate scale of a replaced sample (multipcm_swap_sample), 0 = the chip's own */
} MPCMSlot;

typedef struct {
    const uint8_t *rom;   /* sample region: first 1 MB fixed, 0x100000-0x1fffff banked (bank * 1 MB) */
    int bank;
    int cur_slot, address;
    MPCMSlot slots[28];
    /* port extension (Motor Raid DX): sample indices whose waveform is replaced by an 8-bit loop held outside the
     * chip's ROM (read at addresses 0x200000 up), each played at its own rate scale; envelopes stay the chip's */
    const uint8_t *extra; uint32_t extra_len;
    float swap_scale[512];   /* 0 = sample not replaced */
} MultiPCM;

void multipcm_init(MultiPCM *m, const uint8_t *rom, float out_rate);
void multipcm_swap_sample(MultiPCM *m, int index, float rate_scale);   /* play the extra loop for this sample */
void multipcm_write(MultiPCM *m, int offset, uint8_t data);
void multipcm_sample(MultiPCM *m, int32_t *l, int32_t *r);

#endif
