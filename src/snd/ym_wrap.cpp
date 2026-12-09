// YM3438 for the Model 1 sound board, using ymfm (BSD-3-Clause, Aaron Giles; see ref/mame/m1audio/LICENSE).
// C interface: ym_init(clock), ym_write/ym_read (offset 0-3), ym_sample() -> one sample at the chip's own rate.
// Timers: ymfm asks for a callback after N input clocks; they are counted down here as samples are generated.
#include "ymfm_opn.h"
#include <cstdint>

namespace {
struct Intf : ymfm::ymfm_interface {
    int32_t timer_left[2] = { -1, -1 };   // input clocks until expiry, -1 = off
    void ymfm_set_timer(uint32_t tnum, int32_t clocks) override { timer_left[tnum] = clocks; }
    void tick(int32_t clocks)
    {
        for (uint32_t t = 0; t < 2; t++) {
            if (timer_left[t] < 0) continue;
            timer_left[t] -= clocks;
            if (timer_left[t] <= 0) { timer_left[t] = -1; m_engine->engine_timer_expired(t); }
        }
    }
};
Intf intf;
ymfm::ym3438 *chip;
uint32_t clocks_per_sample;
}

extern "C" {
uint32_t ym_init(uint32_t clock)
{
    chip = new ymfm::ym3438(intf);
    chip->reset();
    uint32_t rate = chip->sample_rate(clock);
    clocks_per_sample = clock / rate;
    return rate;
}
void ym_write(uint32_t offset, uint8_t data) { chip->write(offset & 3, data); }
uint8_t ym_read(uint32_t offset) { return chip->read(offset & 3); }
void ym_sample(int32_t *l, int32_t *r)
{
    ymfm::ym3438::output_data out;
    chip->generate(&out, 1);
    intf.tick((int32_t)clocks_per_sample);
    *l = out.data[0];
    *r = out.data[1];
}
}
