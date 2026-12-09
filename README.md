# Hornet-41: Daytona USA (Revision A) for Windows

A static recompilation of Sega's Daytona USA (original Model 2 board, MAME set `daytona`, Revision A, no hacks)
into a native Windows program. Built from the Motor Raid, Gunblade NY and Virtual-On ports' tools and code.
No ROM data is in this repository.

## What runs how

| Part | Hardware | Here |
|---|---|---|
| Main CPU | i960KB, 25 MHz | recompiled to C (`tools/i960recomp.py --daytona`) |
| Geometry | MB86234 TGP | its microcode (uploaded from the data ROM) recompiled to C (`tools/tgprecomp.py`) |
| Video | Model 2 rasteriser + tile chip | OpenGL renderer from the Motor Raid port (`src/video/m2video.c`) |
| Sound | Model 1 sound board: 68000, 2x MultiPCM, YM3438 | 68000 recompiled (`tools/m68krecomp.py`), chips emulated (`src/snd/m1snd.c`), SDL3 output |
| I/O | Model 1 I/O board through MB8421 dual-port RAM | high-level (`src/board/dpram.c`), EEPROM in `nvram/daytona_eeprom.bin` |
| Force feedback | drive board 838-10646, Z80 + epr-16488a | the board's own program on a Z80 core (`src/platform/ffb.c`), the PC wheel as motor and sensor |

## Building

Needs Python 3, clang (`CLANG_DIR`, `tools/llvm*/bin`, or PATH) and SDL3 in `tools/sdl3/SDL3-*`.

1. Put the Revision A files of `daytona.zip` (the files at the root of the zip, not its hack folders) in `roms/`,
   plus `epr-16488a.ic12` (drive board) for force feedback.
2. `python tools/build.py` builds `daytona.exe` (the game) and `work/daytona_boot.exe` (headless boot test).

Code entry points the static discovery cannot see are found at run time: when the game reaches code that was not
compiled it stops, logs `i960: no compiled code at ...` and writes the address to `work/i960_extra_entries.txt`.
Append it to `work/i960_known_entries.txt` and rebuild. `work/discover_loop.sh` (boot) and `work/race_loop.sh`
(scripted race) do this automatically.

## Running

`daytona.exe [romdir] [--scale N] [--res N|auto] [--aspect W:H] [--no-gamma] [--shot FRAME file.bmp]`

- Alt+Enter: fullscreen. Log: `work/daytona_log.txt`.
- `M2_SCRIPT="first-last:coin,first-last:start,first-last:gas"` holds inputs over frame ranges (tests).

### Options (`nvram/daytona_port.ini`, written on first run)

- `widescreen`: 0 off, 1 16:10, 2 16:9, 3 21:9 (the 3D view opens out at the sides).
- `resolution`: 0 follow the window, N = N x 384 lines.
- `dither`: 0 translucent polygons blended 50%, 1 original checkerboard, 2 checkerboard in output pixels.

`--aspect` / `--res` replace the saved values for one run.

### Controls (`nvram/daytona_input.ini`, written on first run)

DirectInput wheel (a force feedback one is preferred), XInput pad, keyboard. Wheel defaults are for a
Thrustmaster T300 in PC mode: steering X, accelerator RZ, brake Y, paddles 1/2 shift up/down, VR buttons 3-6,
coin 9, start 10. Pressed wheel button numbers are written to the log, to fix the mapping.
`steer_degrees` (default 270) is the wheel rotation that covers the arcade wheel's range.

### Force feedback

- At start-up the drive board calibrates as the cabinet does: it turns the wheel left, then right. Keep hands off
  for about 15 seconds. The log says `ffb: drive board ready: calibrated` (or `CALIBRATION FAILED`).
- If the wheel moves the wrong way during calibration, the force direction is flipped and the board restarted.
- `ffb_gain` (percent) and `drive_dip` (hex, the board's DIP switches, default ff) in `daytona_input.ini`.
- The game's commands to the board are logged as `drive cmd xx` (first 200 changes).

## Notes (found while porting)

- Program memory: boot copies ROM 0x0-0x1ffff to RAM 0x200000; 0x220000-0x23ffff mirrors ROM 0x20000+. The
  recompiler emits each function at both addresses.
- Data tables hold function pointers to word-aligned code (e.g. 0x221664 at prog 0x34878, 0x225e6c at 0x255c8),
  so Daytona's discovery takes 4-aligned data words as code candidates (`DATA_ALIGN`), not only 16-aligned.
- Link mode: EEPROM byte 0x0b; the factory default (1) waits at NETWORK CHECKING. The first-run EEPROM is the
  program's defaults (prog 0x39d60) with byte 0x0b = 0 (standalone) and the write counter 0x7c = 1, CRC-16
  (table prog 0x39de0, bytes 0x0a-0x7f) at byte 8.
- I/O: DPRAM byte i at 0x1c00000 + 2i. Analog 0-7 (0 steering, 1 gas, 2 brake), 8/9/10 IN0/IN1/IN2, 14 = 0xff,
  15 lamps, 17 drive board command (one per frame), 32 command (1 refresh, 3 EEPROM read, 2 write), 33 status.
- Gears (IN1 bits 4-6): N 0, 1st 2, 2nd 1, 3rd 6, 4th 5.
- The race code asks the TGP for results it reads from buffer RAM (writes -1 to 0x91fff0, polls it at prog
  0x11c74). The TGP therefore runs as soon as it gets input; catching it up only at scheduler events made each
  race frame take about 7 vblanks (8 fps).
- Drive board: command on its port 0x27 (0x10-0x6f effects, 0x7x spring, 0x0x mode), reply on 0x23, motor on
  0x46 (bits 0-5 inverted power, bit 7 low = left, bit 6 low = right), ADC channel 0 read MSB first. Its interrupt
  rate is taken as 4 MHz / 4096 = 976.5625 Hz: the program's one-second calibration waits count 976 ticks (MAME
  uses vblank). Its RAM self-test writes 0xe000-0xffff, so calibration is tracked by the program counter
  (0x05aa entry, 0x065d exit), not by RAM flags. `tests/drivetest.c` runs the board on a simulated wheel.

## MAME is not a rendering reference

The goal is exactly the picture of the real hardware. MAME's Model 2 rendering only technically works: it
displays incorrectly and cannot be trusted. Matching MAME's output, or MAME's colour code, does not make the
port's picture right. MAME code may be read for memory maps and register meanings only. Visual correctness is
judged against the real hardware.

## Colour output

The game writes its colour translation table (0x1810000) as `100 + colour/31 x luma/32 x 155` for polygons and
`100 + 5 x colour` for the tile layer (column 0x40); a zero component is 0. So in the game's table 100 is black
and 255 full: the output stage maps `(v - 100) x 255 / 155`, which makes the tile layer an exact linear 5-to-8-bit
expansion and polygons `colour x luma / 32`. MAME's stage (`(v - 64) x 255 / 191`) left the game's black at 48,
which paled every colour toward white (most visibly the player's car). `--no-gamma` shows the table's raw values.

## Not verified

- How a texel's luma-table value and the polygon's lighting combine (`table x lighting / 256`, capped at 63) is
  still MAME's formula; nothing in the game's data has decided it yet.
- T300 button numbers other than the pedals.
