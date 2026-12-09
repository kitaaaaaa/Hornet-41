/* Yamaha YMW-258-F 'GEW8' (Sega 315-5560 "MultiPCM"): C port of MAME's gew.cpp + multipcm.cpp.
 *
 * Original: license BSD-3-Clause, copyright-holders Miguel Angel Horna (ElSemi), for Model 2 Emulator and MAME;
 * information by R. Belmont and the YMF278B (OPL4) manual. This port keeps the same algorithms and tables;
 * the chip is run at the output rate (44100 Hz) instead of clock / 224, so pitch, envelope and LFO steps are
 * computed for that rate exactly as MAME computes them for its own stream rate. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "multipcm.h"

enum { TL_SHIFT = 12, EG_SHIFT = 16, LFO_SHIFT = 8 };
enum { ATTACK, DECAY1, DECAY2, RELEASE };

static const double BASE_TIMES[64] = {
    0, 0, 0, 0, 6222.95, 4978.37, 4148.66, 3556.01, 3111.47, 2489.21, 2074.33, 1778.00,
    1555.74, 1244.63, 1037.19, 889.02, 777.87, 622.31, 518.59, 444.54, 388.93, 311.16, 259.32, 222.27,
    194.47, 155.60, 129.66, 111.16, 97.23, 77.82, 64.85, 55.60, 48.62, 38.91, 32.43, 27.80,
    24.31, 19.46, 16.24, 13.92, 12.15, 9.75, 8.12, 6.98, 6.08, 4.90, 4.08, 3.49,
    3.04, 2.49, 2.13, 1.90, 1.72, 1.41, 1.18, 1.04, 0.91, 0.73, 0.59, 0.50, 0.45, 0.45, 0.45, 0.45 };
static const float LFO_FREQ[8] = { 0.168f, 2.019f, 3.196f, 4.206f, 5.215f, 5.888f, 6.224f, 7.066f };
static const float PHASE_SCALE_LIMIT[8] = { 0.0f, 3.378f, 5.065f, 6.750f, 10.114f, 20.170f, 40.180f, 79.307f };
static const float AMPLITUDE_SCALE_LIMIT[8] = { 0.0f, 0.4f, 0.8f, 1.5f, 3.0f, 6.0f, 12.0f, 24.0f };
static const int32_t VALUE_TO_CHANNEL[32] = { 0, 1, 2, 3, 4, 5, 6, -1, 7, 8, 9, 10, 11, 12, 13, -1,
                                              14, 15, 16, 17, 18, 19, 20, -1, 21, 22, 23, 24, 25, 26, 27, -1 };

/* tables shared by every chip (they depend only on the rate) */
static float rate;
static uint32_t attack_step[0x40], decay_release_step[0x40], freq_step_table[0x400];
static int32_t left_pan_table[0x800], right_pan_table[0x800], linear_to_exp_volume[0x400], total_level_steps[2];
static int32_t pitch_table[256], amplitude_table[256], pitch_scale_tables[8][256], amplitude_scale_tables[8][256];
static int tables_ready;

static uint32_t value_to_fixed(uint32_t bits, float value) { return (uint32_t)((float)(1 << bits) * value); }

static void init_tables(float r)
{
    rate = r;
    for (int level = 0; level < 0x80; ++level) {
        float vol_db = (float)level * (-24.0f) / 64.0f, total_level = powf(10.0f, vol_db / 20.0f) / 4.0f;
        for (int pan = 0; pan < 0x10; ++pan) {
            float pl, pr;
            if (pan == 0x8) { pl = 0.0f; pr = 0.0f; }
            else if (pan == 0x0) { pl = 1.0f; pr = 1.0f; }
            else if (pan & 0x8) {
                pl = 1.0f;
                int inv = 0x10 - pan;
                pr = powf(10.0f, ((float)inv * (-12.0f) / 4.0f) / 20.0f);
                if ((inv & 0x7) == 7) pr = 0.0f;
            } else {
                pr = 1.0f;
                pl = powf(10.0f, ((float)pan * (-12.0f) / 4.0f) / 20.0f);
                if ((pan & 0x7) == 7) pl = 0.0f;
            }
            left_pan_table[(pan << 7) | level] = (int32_t)value_to_fixed(TL_SHIFT, pl * total_level);
            right_pan_table[(pan << 7) | level] = (int32_t)value_to_fixed(TL_SHIFT, pr * total_level);
        }
    }
    for (int i = 0; i < 0x400; ++i) freq_step_table[i] = value_to_fixed(TL_SHIFT, rate * (1024.0f + (float)i) / 1024.0f);
    for (int i = 4; i < 0x40; ++i) {
        attack_step[i] = (uint32_t)((float)(0x400 << EG_SHIFT) / (float)(BASE_TIMES[i] * 44100.0 / 1000.0));
        decay_release_step[i] = (uint32_t)((float)(0x400 << EG_SHIFT) / (float)(BASE_TIMES[i] * 14.32833 * 44100.0 / 1000.0));
    }
    attack_step[0] = attack_step[1] = attack_step[2] = attack_step[3] = 0;
    attack_step[0x3f] = 0x400 << EG_SHIFT;
    decay_release_step[0] = decay_release_step[1] = decay_release_step[2] = decay_release_step[3] = 0;
    total_level_steps[0] = (int32_t)(-(float)(0x80 << TL_SHIFT) / (78.2f * 44100.0f / 1000.0f));
    total_level_steps[1] = (int32_t)((float)(0x80 << TL_SHIFT) / (78.2f * 2 * 44100.0f / 1000.0f));
    for (int i = 0; i < 0x400; ++i) {
        float db = -(96.0f - (96.0f * (float)i / (float)0x400));
        linear_to_exp_volume[i] = (int32_t)value_to_fixed(TL_SHIFT, powf(10.0f, db / 20.0f));
    }
    for (int i = 0; i < 256; ++i) {
        if (i < 64) pitch_table[i] = i * 2 + 128;
        else if (i < 128) pitch_table[i] = 383 - i * 2;
        else if (i < 192) pitch_table[i] = 384 - i * 2;
        else pitch_table[i] = i * 2 - 383;
        amplitude_table[i] = i < 128 ? 255 - (i * 2) : (i * 2) - 256;
    }
    for (int t = 0; t < 8; ++t) {
        float limit = PHASE_SCALE_LIMIT[t];
        for (int i = -128; i < 128; ++i) {
            float value = (limit * (float)i) / 128.0f;
            pitch_scale_tables[t][i + 128] = (int32_t)value_to_fixed(LFO_SHIFT, powf(2.0f, value / 1200.0f));
        }
        limit = -AMPLITUDE_SCALE_LIMIT[t];
        for (int i = 0; i < 256; ++i) {
            float value = (limit * (float)i) / 256.0f;
            amplitude_scale_tables[t][i] = (int32_t)value_to_fixed(LFO_SHIFT, powf(10.0f, value / 20.0f));
        }
    }
    tables_ready = 1;
}

static uint8_t rd(MultiPCM *m, uint32_t a)
{
    a &= 0x3fffff;
    if (a < 0x100000) return m->rom ? m->rom[a] : 0;
    if (a < 0x200000) return m->rom ? m->rom[(uint32_t)m->bank * 0x100000u + (a - 0x100000)] : 0;   /* MAME: banks of the region, entry n at n MB */
    if (m->extra && a - 0x200000 < m->extra_len) return m->extra[a - 0x200000];   /* port extension: replaced loop */
    return 0;
}

static void update_step(MPCMSlot *s)
{
    uint8_t oct = (uint8_t)((s->octave - 1) & 0xf);
    uint32_t pitch = freq_step_table[s->pitch];
    if (oct & 0x8) pitch >>= (16 - oct); else pitch <<= oct;
    s->step = (uint32_t)((float)pitch / rate);
    if (s->swap_scale > 0) s->step = (uint32_t)((float)s->step * s->swap_scale);   /* replaced sample: its own pitch */
}

void multipcm_swap_sample(MultiPCM *m, int index, float rate_scale)
{
    if (index >= 0 && index < 512) m->swap_scale[index] = rate_scale;
}

static uint32_t get_rate(const uint32_t *steps, int32_t r, uint32_t val)
{
    if (val == 0) return steps[0];
    if (val == 0xf) return steps[0x3f];
    int x = 4 * (int)val + r;
    if (x < 0) x = 0;
    if (x > 0x3f) x = 0x3f;
    return steps[x];
}

static void envelope_calc(MPCMSlot *s)
{
    int32_t octave = s->octave;
    if (octave & 8) octave -= 16;
    int32_t r = s->sample.key_rate_scale != 0xf ? (octave + s->sample.key_rate_scale) * 2 + ((s->pitch >> 9) & 1) : 0;
    s->eg.attack_rate = (int32_t)get_rate(attack_step, r, s->sample.attack_reg);
    s->eg.decay1_rate = (int32_t)get_rate(decay_release_step, r, s->sample.decay1_reg);
    s->eg.decay2_rate = (int32_t)get_rate(decay_release_step, r, s->sample.decay2_reg);
    s->eg.release_rate = (int32_t)get_rate(decay_release_step, r, s->sample.release_reg);
    s->eg.decay_level = 0xf - s->sample.decay_level;
}

static int32_t envelope_update(MPCMSlot *s)
{
    switch (s->eg.state) {
    case ATTACK:
        s->eg.volume += (int32_t)(((int64_t)((0x817 << (EG_SHIFT - 1)) - s->eg.volume) * s->eg.attack_rate) >> 24);
        if (s->eg.volume >= (0x3ff << EG_SHIFT)) {
            s->eg.state = DECAY1;
            if (s->eg.decay1_rate >= (0x400 << EG_SHIFT)) s->eg.state = DECAY2;
            s->eg.volume = 0x3ff << EG_SHIFT;
        }
        break;
    case DECAY1:
        s->eg.volume -= s->eg.decay1_rate;
        if (s->eg.volume <= 0) s->eg.volume = 0;
        if (s->eg.volume >> (EG_SHIFT + 6) <= s->eg.decay_level) s->eg.state = DECAY2;
        break;
    case DECAY2:
        s->eg.volume -= s->eg.decay2_rate;
        if (s->eg.volume <= 0) s->eg.volume = 0;
        break;
    case RELEASE:
        s->eg.volume -= s->eg.release_rate;
        if (s->eg.volume <= 0) { s->eg.volume = 0; s->playing = 0; }
        break;
    default:
        return 1 << TL_SHIFT;
    }
    return linear_to_exp_volume[s->eg.volume >> EG_SHIFT];
}

static void retrigger(MPCMSlot *s)
{
    s->offset = 0;
    s->prev_sample = 0;
    s->total_level = s->dest_total_level << TL_SHIFT;
    envelope_calc(s);
    s->eg.state = ATTACK;
    s->eg.volume = (0x3ff - 0x2a0) << EG_SHIFT;
}

static void lfo_compute_step(MPCMLfo *l, uint32_t freq, uint32_t scale, int amplitude)
{
    float step = LFO_FREQ[freq] * 256.0f / rate;
    l->phase_step = (uint32_t)((float)(1 << LFO_SHIFT) * step);
    l->table = amplitude ? amplitude_table : pitch_table;
    l->scale = amplitude ? amplitude_scale_tables[scale] : pitch_scale_tables[scale];
}

static int32_t lfo_step(MPCMLfo *l)
{
    l->phase = (uint16_t)(l->phase + l->phase_step);
    int32_t p = l->table[(l->phase >> LFO_SHIFT) & 0xff];
    p = l->scale[p];
    return p << (TL_SHIFT - LFO_SHIFT);
}

static void init_sample(MultiPCM *m, MPCMSample *smp, uint32_t index)
{
    uint32_t a = index * 12;
    smp->start = ((uint32_t)rd(m, a) << 16) | ((uint32_t)rd(m, a + 1) << 8) | rd(m, a + 2);
    smp->format = (uint8_t)((smp->start >> 20) & 0xfe);
    smp->start &= 0x3fffff;
    smp->loop = ((uint32_t)rd(m, a + 3) << 8) | rd(m, a + 4);
    smp->end = 0x10000 - (((uint32_t)rd(m, a + 5) << 8) | rd(m, a + 6));
    smp->attack_reg = (rd(m, a + 8) >> 4) & 0xf;
    smp->decay1_reg = rd(m, a + 8) & 0xf;
    smp->decay2_reg = rd(m, a + 9) & 0xf;
    smp->decay_level = (rd(m, a + 9) >> 4) & 0xf;
    smp->release_reg = rd(m, a + 10) & 0xf;
    smp->key_rate_scale = (rd(m, a + 10) >> 4) & 0xf;
    smp->lfo_vibrato_reg = rd(m, a + 7);
    smp->lfo_amplitude_reg = rd(m, a + 11) & 0xf;
}

static void write_slot(MultiPCM *m, MPCMSlot *s, int reg, uint8_t data)
{
    s->regs[reg] = data;
    switch (reg) {
    case 0: s->pan = (data >> 4) & 0xf; break;
    case 1:
        init_sample(m, &s->sample, s->regs[1] | ((s->regs[2] & 1) << 8));
        {   /* port extension: a replaced sample plays the extra loop (envelope and LFO from the chip's own header) */
            int idx = s->regs[1] | ((s->regs[2] & 1) << 8);
            s->swap_scale = m->extra ? m->swap_scale[idx] : 0.0f;
            if (s->swap_scale > 0) {
                s->sample.start = 0x200000; s->sample.format = 0;
                s->sample.loop = 0; s->sample.end = m->extra_len;
            }
            update_step(s);
        }
        s->regs[7] =(uint8_t)((s->sample.attack_reg << 4) | s->sample.decay1_reg);
        s->regs[8] = (uint8_t)((s->sample.decay_level << 4) | s->sample.decay2_reg);
        s->regs[9] = (uint8_t)((s->sample.key_rate_scale << 4) | s->sample.release_reg);
        write_slot(m, s, 6, s->sample.lfo_vibrato_reg);
        write_slot(m, s, 10, s->sample.lfo_amplitude_reg);
        if (s->playing) retrigger(s);
        break;
    case 2: case 3:
        s->octave = s->regs[3] >> 4;
        s->pitch = (uint16_t)(((s->regs[3] & 0xf) << 6) | (s->regs[2] >> 2));
        update_step(s);
        break;
    case 4:
        if (data & 0x80) { s->playing = 1; retrigger(s); }
        else if (s->playing) {
            if (s->sample.release_reg != 0xf) s->eg.state = RELEASE; else s->playing = 0;
        }
        break;
    case 5:
        s->dest_total_level = (data >> 1) & 0x7f;
        if (!(data & 1)) s->total_level_step = (s->total_level >> TL_SHIFT) > s->dest_total_level ? total_level_steps[0] : total_level_steps[1];
        else s->total_level = s->dest_total_level << TL_SHIFT;
        break;
    case 6: case 10:
        s->lfo_frequency = (s->regs[6] >> 3) & 7;
        s->vibrato = s->regs[6] & 7;
        s->tremolo = s->regs[10] & 7;
        if (data) {
            lfo_compute_step(&s->pitch_lfo, s->lfo_frequency, s->vibrato, 0);
            lfo_compute_step(&s->amplitude_lfo, s->lfo_frequency, s->tremolo, 1);
        }
        break;
    case 7: case 8: case 9:
        s->sample.attack_reg = s->regs[7] >> 4;
        s->sample.decay1_reg = s->regs[7] & 0xf;
        s->sample.decay_level = s->regs[8] >> 4;
        s->sample.decay2_reg = s->regs[8] & 0xf;
        s->sample.key_rate_scale = s->regs[9] >> 4;
        s->sample.release_reg = s->regs[9] & 0xf;
        envelope_calc(s);
        break;
    }
}

void multipcm_init(MultiPCM *m, const uint8_t *rom, float out_rate)
{
    memset(m, 0, sizeof *m);
    m->rom = rom;
    if (!tables_ready) init_tables(out_rate);
}

void multipcm_write(MultiPCM *m, int offset, uint8_t data)
{
    switch (offset) {
    case 0: if (m->address < 11 && m->cur_slot >= 0) write_slot(m, &m->slots[m->cur_slot], m->address, data); break;
    case 1: m->cur_slot = VALUE_TO_CHANNEL[data & 0x1f]; break;
    case 2: m->address = data; break;
    }
}

void multipcm_sample(MultiPCM *m, int32_t *outl, int32_t *outr)
{
    int32_t smpl = 0, smpr = 0;
    for (int sl = 0; sl < 28; ++sl) {
        MPCMSlot *s = &m->slots[sl];
        if (!s->playing) continue;
        uint32_t vol = (s->total_level >> TL_SHIFT) | (s->pan << 7);
        uint32_t spos = s->offset >> TL_SHIFT, step = s->step;
        int32_t csample, fpart = (int32_t)(s->offset & ((1 << TL_SHIFT) - 1));
        if (s->sample.format & 4) {
            uint32_t adr = s->sample.start + (spos >> 1) * 3;
            if (!(spos & 1)) csample = (int16_t)((rd(m, adr) << 8) | ((rd(m, adr + 1) & 0xf) << 4));
            else csample = (int16_t)((rd(m, adr + 2) << 8) | (rd(m, adr + 1) & 0xf0));
        } else csample = (int16_t)(rd(m, s->sample.start + spos) << 8);
        int32_t sample = (csample * fpart + s->prev_sample * ((1 << TL_SHIFT) - fpart)) >> TL_SHIFT;
        if (s->vibrato) { step = (uint32_t)(((int64_t)step * lfo_step(&s->pitch_lfo)) >> TL_SHIFT); }
        s->offset += step;
        if (spos ^ (s->offset >> TL_SHIFT)) s->prev_sample = csample;
        if (s->offset >= (s->sample.end << TL_SHIFT)) s->offset -= (s->sample.end - s->sample.loop) << TL_SHIFT;
        if ((s->total_level >> TL_SHIFT) != s->dest_total_level) s->total_level += (uint32_t)s->total_level_step;
        if (s->tremolo) sample = (sample * lfo_step(&s->amplitude_lfo)) >> TL_SHIFT;
        sample = (sample * envelope_update(s)) >> 10;
        smpl += (left_pan_table[vol] * sample) >> TL_SHIFT;
        smpr += (right_pan_table[vol] * sample) >> TL_SHIFT;
    }
    *outl = smpl;
    *outr = smpr;
}
