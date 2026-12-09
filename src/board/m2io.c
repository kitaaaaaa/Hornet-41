/* Model 2A I/O: Sega 315-5649 I/O controller and the 93C46 serial EEPROM (16-bit mode) on its port A/B.
 * Behaviour follows MAME (src/mame/sega/315_5649.cpp, src/devices/machine/eepromser.cpp and the
 * model2a wiring in model2.cpp). Write cycles complete at once (no busy period). */
#include <stdio.h>
#include <string.h>
#include "m2io.h"

/* ---------------- 93C46, 64 x 16 bits ---------------- */
enum { E_RESET, E_START, E_CMD, E_READ, E_WDATA, E_DONE };
static struct {
    uint16_t mem[64];
    int state, cs, clk, di, locked, bits;
    uint32_t accum, shift;
    int cmd, addr;
    const char *path;
} E;

static void ee_save(void)
{
    if (!E.path) return;
    FILE *f = fopen(E.path, "wb");
    if (f) { fwrite(E.mem, 2, 64, f); fclose(f); }
}

/* the settings menu: the chip's 128 bytes as the game stores them, and saving them */
uint8_t *m2io_eeprom(void) { return (uint8_t *)E.mem; }
void m2io_eeprom_save(void) { ee_save(); }

static int ee_do(void)
{
    if (E.state == E_READ) return (E.shift & 0x80000000u) != 0;
    return 1;   /* ready / pulled up */
}

static void ee_command(void)
{
    int op = (int)(E.accum >> 6) & 3, a = (int)E.accum & 63;
    E.bits = 0;
    switch (op) {
    case 0:
        switch (a >> 4) {
        case 0: E.locked = 1; E.state = E_RESET; break;                    /* EWDS */
        case 1: E.cmd = 1; E.shift = 0; E.state = E_WDATA; break;          /* WRAL */
        case 2: if (!E.locked) { for (int i = 0; i < 64; i++) E.mem[i] = 0xffff; ee_save(); E.state = E_DONE; } else E.state = E_RESET; break;
        case 3: E.locked = 0; E.state = E_RESET; break;                    /* EWEN */
        }
        break;
    case 1: E.cmd = 0; E.addr = a; E.shift = 0; E.state = E_WDATA; break;  /* WRITE */
    case 2: E.addr = a; E.shift = 0; E.state = E_READ; break;              /* READ */
    case 3: if (!E.locked) { E.mem[a] = 0xffff; ee_save(); E.state = E_DONE; } else E.state = E_RESET; break;
    }
}

static void ee_clk_rise(void)
{
    switch (E.state) {
    case E_START:
        if (E.di) { E.accum = 0; E.bits = 0; E.state = E_CMD; }
        break;
    case E_CMD:
        E.accum = (E.accum << 1) | (uint32_t)E.di;
        if (++E.bits == 8) ee_command();
        break;
    case E_READ: {
        int bit = E.bits++;
        if (bit % 16 == 0 && bit == 0) E.shift = (uint32_t)E.mem[E.addr & 63] << 16;
        else E.shift = (E.shift << 1) | 1;
        break;
    }
    case E_WDATA:
        E.shift = (E.shift << 1) | (uint32_t)E.di;
        if (++E.bits == 16) {
            if (E.locked) { E.state = E_RESET; break; }
            if (E.cmd == 0) E.mem[E.addr] = (uint16_t)E.shift;
            else for (int i = 0; i < 64; i++) E.mem[i] &= (uint16_t)E.shift;
            ee_save();
            E.state = E_DONE;
        }
        break;
    }
}

static void ee_lines(int cs, int clk, int di)
{
    E.di = di;
    if (cs != E.cs) {
        E.cs = cs;
        if (cs) { if (E.state == E_RESET) E.state = E_START; }
        else E.state = E_RESET;
        E.clk = clk;   /* a clock edge together with CS rising is ignored, as in MAME */
        return;
    }
    if (clk != E.clk) {
        E.clk = clk;
        if (clk && E.cs) ee_clk_rise();
    }
}

/* ---------------- 315-5649 ---------------- */
static struct {
    uint8_t port[7], config, mode, an_ch, ctrlmode;
} IO;

M2Inputs m2_inputs = { 0xff, 0xff, 0xff, 0xff, { 0x00, 0x00, 0x80, 0xff, 0xff, 0xff, 0xff, 0xff } };

static void port_out(int n, uint8_t v)
{
    if (n == 0) {   /* port A: EEPROM lines and control mode */
        IO.ctrlmode = v & 1;
        ee_lines((v >> 6) & 1, (v >> 7) & 1, (v >> 5) & 1);
    }
    /* ports E (billboard) and F (lamps) are not connected */
}

static uint8_t port_in(int n)
{
    switch (n) {
    case 1: {   /* port B: IN0, or EEPROM DO in control mode */
        uint8_t d = m2_inputs.in0;
        return IO.ctrlmode ? (uint8_t)(0xc0 | (ee_do() << 5) | 0x10 | (d & 0x0f)) : d;
    }
    case 2: return m2_inputs.in1;
    case 3: return m2_inputs.in2;
    case 6: return m2_inputs.sw;
    default: return 0xff;
    }
}

uint8_t m2io_read(int reg)
{
    switch (reg) {
    case 0: case 1: case 2: case 3: case 4: case 5: case 6:
        return (IO.config >> reg) & 1 ? port_in(reg) : IO.port[reg];
    case 0x0d: return 0x0c;
    case 0x0f: { uint8_t v = m2_inputs.analog[IO.an_ch]; IO.an_ch = (IO.an_ch + 1) & 7; return v; }
    default: return 0xff;
    }
}

void m2io_write(int reg, uint8_t v)
{
    switch (reg) {
    case 0: case 1: case 2: case 3: case 4: case 5: case 6: IO.port[reg] = v; port_out(reg, v); break;
    case 0x08: IO.config = v; break;
    case 0x0e: IO.mode = v; break;
    case 0x0f: IO.an_ch = v & 7; break;
    }
}

void m2io_init(const char *eeprom_path)
{
    memset(&IO, 0xff, sizeof IO.port);
    IO.config = 0xff; IO.mode = 0; IO.an_ch = 0; IO.ctrlmode = 0;
    memset(&E, 0, sizeof E);
    E.locked = 1;
    E.state = E_RESET;
    for (int i = 0; i < 64; i++) E.mem[i] = 0xffff;   /* blank chip */
    E.path = eeprom_path;
    FILE *f = eeprom_path ? fopen(eeprom_path, "rb") : NULL;
    if (f) { size_t n = fread(E.mem, 2, 64, f); fclose(f); fprintf(stderr, "eeprom: loaded %s (%zu words)\n", eeprom_path, n); }
}
