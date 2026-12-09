"""Static recompiler: Motor Raid i960 code -> C.

usage: python tools/i960recomp.py <code.bin> <out_dir> [extra_entries.txt] [--plain] [--dx-twin-engine] [--dx-port] [--manx] [--manx-twin] [--manx-feel]

--plain leaves out the Twin port's patches and stage 7 rewrites (for another program, e.g. Motor Raid DX).

Writes out_dir/i960_NN.c (functions) and out_dir/i960_table.c (address -> function for dispatch).
Semantics follow MAME's i960 core; see src/cpu/i960.h for the runtime model.
"""
import os, re, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from i960discover import Image, discover, load_extra

FUNCS_PER_FILE = 120


# Code inserted before the instruction at an address, for options of the port (each checks its own flag at run
# time, so the game runs unchanged without them). Registers: c->r[0..15] = pfp sp rip r3..r15, c->r[16..30] =
# g0..g14. A goto may only name an instruction of the same function. The code runs from its RAM copy at
# 0x2xxxxx (= ROM address + 0x150000); both copies are patched where the recompiler has them.
# --max-detail / graphics menu (docs/model-format.md section 12): m2_inf_draw = no draw distance (course and
# object rings, polygon budgets), m2_max_detail = no levels of detail (every racer at full detail).
_MAX_DETAIL = {
    # course (0x216A70): it walks the ring of sections out from the player's, alternately forward and back,
    # until the polygons plus a per-section value reach the limit passed in (2000/3000/1500/250) or a step
    # limit (200 or 2). Draw every section once: no limit, forward n/2 steps, back the rest.
    0x216BE8: ['if (m2_inf_draw && c->r[9]) { uint32_t n = c->r[9]; c->r[10] = 0x7fffffffu; c->r[29] = n / 2; c->r[23] = n - 1 - n / 2; }'],
    # racers (loop 0x20182C): only the player's racer takes the full path (body slot 0, front wheel 5, swing arm
    # 11, rear wheel 7, the 15-part rider with its motion); the others go to 0x202F60, whose best level (1) is
    # body slot 1, slots 6 and 10 and a 10-part rider, and lower levels further out. Every racer takes the player's path.
    0x201850: ['if (m2_max_detail) goto L_201854;'],
    # 0x202F60 is still called elsewhere: there, level 1 always (no distance, budget or count tests).
    0x2032F4: ['if (m2_max_detail) { wr32(c, c->r[12] + 0x350u, 1u); c->r[3] = 0; goto L_2033ec; }'],
    # stage object ring (task 0x22110): objects (player's section + k) mod n, k = 0..F forward and -1..-B
    # back, F/B from 0x21FC0[stage * 3 + mode], n at 0x21F5C + stage * 16 (both re-read every pass). Draw the
    # whole ring once: F = n / 2, B = n - 1 - n / 2 (n = 0, the tutorial: the game's own limits).
    0x224DC: ['if (m2_inf_draw) { uint32_t n = rd32(c, 0x21f5cu + (c->r[16] << 4)); if (n) c->r[20] = n / 2; }'],
    0x2255C: ['if (m2_inf_draw) { uint32_t n = rd32(c, c->r[4]); if (n) c->r[20] = n / 2; }'],
    0x22580: ['if (m2_inf_draw) { uint32_t n = rd32(c, 0x21f5cu + (c->r[23] << 4)); if (n) c->r[20] = n - 1 - n / 2; }'],
    0x22604: ['if (m2_inf_draw) { uint32_t n = rd32(c, c->r[4]); if (n) c->r[20] = n - 1 - n / 2; }'],
    # trackside object rows (0x216CD0 / 0x2169A0) and the generic draw helper (0x4EC20) stop at a polygon
    # budget (5000 / 3500 or 3000 / caller's): never stop.
    # Segal's spinning cylinder in the round room (models 0x1DF1-0x1DF4, task 0x8520, made by 0x84E0 at world
    # (-857.0, -387.8, -295.6); identified from a traced frame by its matrices' world position): the task
    # draws and turns it only while the player's progress [0x577E18] is 18..33. Always.
    0x8528: ['if (m2_inf_draw) goto L_8534;'],
    # The other stage objects that test the player's progress before drawing: drawn always. Segal: 0x72E0
    # (hidden at 6..29), 0x7430 (22..58), 0x82B0 (outside its windows at 0x8220, e.g. 3..13 / 69..81; its
    # later event test keeps its own window), 0x8720 (outside 17..22); stage 0: 0x91470 (hidden at 57..59).
    # 0x7F90 starts a one-shot animation when the player enters its window: drawn always, started there.
    # Not patched: 0x7800 (also needs other game state: an event effect), 0x7E00 and 0x1BCF0 (whole range).
    0x7378: ['if (m2_inf_draw) goto L_7380;'],
    0x743C: ['if (m2_inf_draw) goto L_7444;'],
    0x7FA4: ['if (m2_inf_draw && ((int32_t)c->r[21] < (int32_t)c->r[22] || (int32_t)c->r[21] > (int32_t)c->r[23])) goto L_7fc0;'],
    0x82D4: ['if (m2_inf_draw) goto L_82e4;'],
    0x8728: ['if (m2_inf_draw) goto L_8730;'],
    0x9147C: ['if (m2_inf_draw) goto L_91488;'],
    0x216D74: ['if (m2_inf_draw) goto L_216d78;'],
    0x2169E8: ['if (m2_inf_draw) goto L_2169ec;'],
    0x4EC30: ['if (m2_inf_draw) goto L_4ec3c;'],
}
# Settings menu option SEGAL (m2_segal_unlocked, src/ui/menu.c): the bonus course's button code counts as
# entered. Course select: 0x8AFD0 sets it up (default course, flag +0x38 = 0 in the screen's state at
# [0x577A70]); the code checker task 0x8C8F0 steps through a 10-entry jump table (0x8C918) on Punch/Kick and,
# at step 10, puts the cursor on course 6 (stage 6, Segal) and sets +0x38. Go to step 10 once per visit.
_SEGAL = {
    0x8AFD0: ['m2_segal_done = 0;'],
    0x8C904: ['if (m2_segal_unlocked && !m2_segal_done) { m2_segal_done = 1; wr32(c, c->r[16] + 0x20u, 10u); }'],
    # steering task 0x8B180: cursor = (cursor +/- 1) mod N (N = 5: courses 0-4), and from course 6 straight
    # back to 0, so Segal is only reached by the code. Unlocked: steer round 0, 1, 2, 3, 4, 6.
    0x8B1E4: ['if (m2_segal_unlocked) { int32_t p = c->r[20] == 6u ? 5 : (int32_t)c->r[20]; p = ((int32_t)c->r[23] <= 0 ? p + 1 : p + 5) % 6; c->r[20] = p == 5 ? 6u : (uint32_t)p; goto L_8b214; }'],
}
# RACE MODE (EEPROM settings byte 8, live at 0x5194C4): 0 STANDARD, 1 LONG, n >= 2 = n - 1 laps. A
# standalone cabinet only uses bit 0 (0x13BB0 -> 0x518F00) and the test menu only offers 0/1 there; the
# lap total 0x517AEC comes from per-stage tables at 0x26430. The settings menu offers the lap counts: use them.
_LAPS = {
    0x264DC: ['{ uint32_t m = rd8(c, 0x5194c4u); if (m >= 2u && m <= 21u) c->r[20] = m - 1u; }'],
}
# Settings menu option BIKE COLOR (m2_alt_color): the character select code Punch, Kick, Kick, Punch, Punch,
# Kick, Kick, Punch (button list 0x37E90, -1 = Punch, +1 = Kick, run by the code tasks set up at 0x380F0)
# calls 0x37FB0, which sets bit 2 of 0x517168: the player's bike in the CPU racers' colours. The character
# select (0x38124) and 0x276A8 clear the code bits; keep bit 2 set when the option is on.
_ALT_COLOR = {
    0x38124: ['if (m2_alt_color) c->r[20] |= 4u;'],
    0x276A8: ['if (m2_alt_color) c->r[20] |= 4u;'],
}
# Stage 7 (src/board/manx.c): a Manx TT circuit. The game's code reads the stage number through m2_stage_rd
# (every "ld 0x517AE0"; see emit), which gives the donor stage for stage 7, so its tables and switches act as
# for that stage; these patches make the stage's own differences.
_STAGE7 = {
    # course routine (0x9B660 / 0x9B690 / 0x9B6C0): g0 = {count, list} from 0x2990840[stage] for the course
    # draw 0x216A70: the Manx section list
    0x9B688: ['if (m2_stage7(c)) c->r[16] = m2_stage7_list();'],
    0x9B6B8: ['if (m2_stage7(c)) c->r[16] = m2_stage7_list();'],
    0x9B6E8: ['if (m2_stage7(c)) c->r[16] = m2_stage7_list();'],
    # course draw: per drawn section i it sets flag [0x517A10][i] = 1 and adds the per-section value
    # [0x517140][i * 12 + 8]; both tables are sized for the donor's sections (0x9EC0), so for sections past
    # them: no flag, value 0
    0x216C9C: ['if (m2_stage7_skip(c, c->r[22])) { c->r[20] = 0; goto L_216cac; }'],
    # section count (0x9EC0, a switch on the stage's course number): the Manx course's
    0x9EC0: ['if (m2_stage7(c)) { c->r[16] = m2_stage7_sections(); goto L_9f34; }'],
    # collision set-up 0x2150A0: the TGP takes the stage's six copro tables (command 0x0D with the directory
    # entry, 7: src/board/manx.c), the i960 the stage's two grids (tools/manxcourse.py)
    0x2150D4: ['if (m2_stage7(c)) c->r[23] = 7u;'],
    0x2150E4: ['if (m2_stage7(c)) { c->r[16] = m2_stage7_grid(0); c->r[17] = m2_stage7_grid(1); }'],
    # stage objects (0xA000, a switch on the stage: the list 0x517130 the stage's objects come from; How to
    # Play's holds its scripted lesson, banners included): the default case, the empty list 0xAC70
    0xA000: ['if (m2_stage7(c)) goto L_a08c;'],
    # racers (0xDE80): on How to Play every racer gets the handler 0x20C630 (otherwise only racers 7 and up)
    0xDED8: ['if (m2_stage7(c)) goto L_dedc;'],
    # walls (src/board/manx.c m2_stage7_wall): after the racer update's front and rear wheel ground lookups
    # (0x215370, racer in r5), keep the wheel's next-frame point out of the Manx wall strips
    0x20F7D4: ['if (m2_stage7(c)) m2_stage7_wall(c, c->r[5], 0);'],
    0x20F808: ['if (m2_stage7(c)) m2_stage7_wall(c, c->r[5], 1);'],
}
# Daytona USA (Rev A): draw distance and detail (traced from the game's code, work/prog_dis.txt)
_DAYTONA_DETAIL = {
    # course (0x17A80): draws the cells listed at 0x5016C0, a 5x5 window around the camera's cell picked by
    # 0x172E8 from the course's 16x16 grid (cell table 0x501420, 256 entries for every course). Draw all 256.
    0x17A80: ['if (m2_inf_draw) { c->r[8] = 256u; goto L_17a94; }'],
    0x17A98: ['if (m2_inf_draw) { c->r[9] = 256u - c->r[8]; goto L_17a9c; }'],
    # polygon budget (0x5010E8 running count against the limit 0x5010F4): cells (0x17CF8) and objects
    # (0x17ACC) past the limit are dropped. No limit.
    0x17D18: ['if (m2_inf_draw || m2_max_detail) goto L_17d2c;'],
    0x17AF0: ['if (m2_inf_draw || m2_max_detail) goto L_17b04;'],
    # cars (0x95A0): a car is drawn only if its cell is in the window (0x501520) and it is within 256 ahead;
    # its level (0xD0) is 1..4 by distance (256 / 100 / 35 / 20), 4 the full model.
    0x960C: ['if (m2_inf_draw) goto L_9610;'],
    0x967C: ['if (m2_inf_draw) goto L_9680;'],
    # its sideways test (|x| - 5 >= z: off screen) is for the 4:3 picture; widescreen scales x by 4:3 / aspect
    0x964C: ['{ union { uint32_t u; float f; } x = { c->r[16] }; x.f *= m2_cull_x; c->r[16] = x.u; }'],
    0x9680: ['if (m2_max_detail) { c->r[9] = 4u; c->r[12]++; c->r[13]++; c->r[14]++; c->r[15]++; goto L_96b8; }'],
    # car dispatch (0x82FC): level 4 is drawn only while its per-frame count (0x503204) lasts, else the next
    # level down. Level 4 always.
    0x8328: ['if (m2_max_detail) goto L_8340;'],
    # steering (0x5788): the wheel byte - 0x80, its size less 5 (under 5: centre), capped at 75, x 255 / 150. No
    # deadzone (user's choice): less 0, capped at 80, x 255 / 160 (the same full lock at 80 from centre)
    0x57D8: ['c->r[17] = 0u;'],
    0x582C: ['c->r[4] = 0xa0u;'],
}
PATCHES = dict(_SEGAL)
PATCHES.update(_ALT_COLOR)
PATCHES.update(_LAPS)
for _a, _code in _STAGE7.items():
    PATCHES[_a] = _code
    if _a >= 0x200000:
        PATCHES[_a - 0x150000] = [re.sub(r'goto L_([0-9a-f]+)', lambda m: 'goto L_%x' % (int(m.group(1), 16) - 0x150000), l)
                                  for l in _code]
for _a, _code in _MAX_DETAIL.items():
    PATCHES[_a] = _code
    if _a >= 0x200000:   # the ROM original of the RAM copy, with its own labels
        PATCHES[_a - 0x150000] = [re.sub(r'goto L_([0-9a-f]+)', lambda m: 'goto L_%x' % (int(m.group(1), 16) - 0x150000), l)
                                  for l in _code]


def sx(v, bits):
    v &= (1 << bits) - 1
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


def R(n):
    return 'c->r[%d]' % n


class FuncEmitter:
    def __init__(self, img, entry, fn):
        self.img, self.entry, self.fn = img, entry, fn
        self.insns = set(fn['insns'])
        self.out = []
        self.unhandled = []

    def w(self, a):
        return self.img.word(a)

    # ---------- operand helpers ----------
    def ea(self, a, w):
        """C expression for a MEM-format effective address, and instruction length."""
        abase = (w >> 14) & 31
        if not (w >> 12) & 1:
            off = w & 0xfff
            return ('0x%xu' % off if not (w >> 13) & 1 else '(%s + 0x%xu)' % (R(abase), off)), 4
        mode, scale, idx = (w >> 10) & 15, (w >> 7) & 7, w & 31
        d = self.w(a + 4) if mode in (5, 12, 13, 14, 15) else 0
        if mode == 4:
            return R(abase), 4
        if mode == 5:
            return '0x%xu' % ((a + 8 + d) & 0xffffffff), 8
        if mode == 7:
            return '(%s + (%s << %d))' % (R(abase), R(idx), scale), 4
        if mode == 12:
            return '0x%xu' % d, 8
        if mode == 13:
            return '(%s + 0x%xu)' % (R(abase), d), 8
        if mode == 14:
            return '(0x%xu + (%s << %d))' % (d, R(idx), scale), 8
        if mode == 15:
            return '(0x%xu + %s + (%s << %d))' % (d, R(abase), R(idx), scale), 8
        return None, 4

    @staticmethod
    def src1(w):
        return '%du' % (w & 31) if (w >> 11) & 1 else R(w & 31)

    @staticmethod
    def src2(w):
        return '%du' % ((w >> 14) & 31) if (w >> 12) & 1 else R((w >> 14) & 31)

    @staticmethod
    def dst(w):
        return R((w >> 19) & 31)

    def f1(self, w, pair=False):
        if (w >> 11) & 1:
            i = w & 31
            return 'c->fp[%d]' % i if i < 4 else ('1.0' if i == 0x16 else '0.0')
        return 'gd(c, %d)' % (w & 0x1e) if pair else '(double)u2f(%s)' % R(w & 31)

    def f2(self, w, pair=False):
        if (w >> 12) & 1:
            i = (w >> 14) & 31
            return 'c->fp[%d]' % i if i < 4 else ('1.0' if i == 0x16 else '0.0')
        return 'gd(c, %d)' % ((w >> 14) & 0x1e) if pair else '(double)u2f(%s)' % R((w >> 14) & 31)

    def fset(self, a, w, val, pair=False):
        if not (w >> 13) & 1:
            if pair:
                return 'sd(c, %d, %s);' % ((w >> 19) & 0x1e, val)
            return '%s = f2u((float)(%s));' % (self.dst(w), val)
        if not (w & 0x00e00000):
            return 'c->fp[%d] = %s;' % ((w >> 19) & 3, val)
        return 'i960_fatal(c, 0x%x, "fp set to literal");' % a

    def iset(self, a, w, val):
        if (w >> 13) & 1:
            return 'i960_fatal(c, 0x%x, "set on literal");' % a
        return '%s = %s;' % (self.dst(w), val)

    # ---------- control helpers ----------
    def goto(self, a, t):
        if t not in self.insns:
            return 'c->ip = 0x%xu; return;' % t
        if t <= a:
            return 'I960_POLL(c, 0x%xu); goto L_%x;' % (t, t)
        return 'goto L_%x;' % t

    def after_call(self, ret):
        return 'if (c->ip != 0x%xu) return;' % ret

    # ---------- one instruction ----------
    def insn(self, a):
        w = self.w(a)
        op = w >> 24
        L = []
        E = L.append
        if op < 0x20:  # CTRL
            t = (a + sx(w & 0xfffffc, 24)) & 0xfffffffc
            if op == 0x08:
                E(self.goto(a, t))
            elif op == 0x09:
                E('c->cycles += 9; i960_call(c, 0x%xu, 0x%xu); %s' % (t, a + 4, self.after_call(a + 4)))
            elif op == 0x0a:
                E('c->cycles += 7; i960_ret(c); return;')
            elif op == 0x0b:
                E('c->cycles += 5; c->r[30] = 0x%xu; c->ip = 0x%xu; i960_run_fn(c); %s' % (a + 4, t, self.after_call(a + 4)))
            elif op == 0x10:
                E('if (!(c->ac & 7)) { %s }' % self.goto(a, t))
            elif 0x11 <= op <= 0x17:
                E('if (c->ac & %d) { %s }' % (op & 7, self.goto(a, t)))
            else:
                E('i960_fatal(c, 0x%x, "fault instruction");' % a)
            return 4, L
        if op < 0x40:  # COBR
            m1 = (w >> 13) & 1
            s1 = '%du' % ((w >> 19) & 31) if m1 else R((w >> 19) & 31)
            s2 = R((w >> 14) & 31)
            t = (a + sx(w & 0x1ffc, 13)) & 0xfffffffc
            if op < 0x28:
                if op == 0x20:
                    E('%s = !(c->ac & 7);' % R((w >> 19) & 31))
                else:
                    E('%s = (c->ac & %d) ? 1 : 0;' % (R((w >> 19) & 31), op & 7))
                return 4, L
            E('c->cycles += 3;')
            if op in (0x30, 0x37):
                test = '!' if op == 0x30 else ''
                E('if (%s(%s & (1u << (%s & 31)))) { c->ac = (c->ac & ~7u) | 2; %s } else c->ac &= ~7u;'
                  % (test, s2, s1, self.goto(a, t)))
                return 4, L
            if 0x31 <= op <= 0x36:
                E('cmpu(c, %s, %s);' % (s1, s2))
            elif 0x38 <= op <= 0x3f:
                E('cmps(c, %s, %s);' % (s1, s2))
            else:
                self.unhandled.append((a, 'cobr %02x' % op)); E('i960_fatal(c, 0x%x, "cobr");' % a); return 4, L
            mask = op & 7
            if mask == 0:
                E('if (!(c->ac & 7)) { %s }' % self.goto(a, t))
            else:
                E('if (c->ac & %d) { %s }' % (mask, self.goto(a, t)))
            return 4, L
        if op >= 0x80:  # MEM
            ea, ln = self.ea(a, w)
            if ea is None:
                E('i960_fatal(c, 0x%x, "bad MEMB mode");' % a); return 4, L
            ret = a + ln
            d = (w >> 19) & 31
            E('c->cycles += 3;')
            if op == 0x80: E('%s = rd8(c, %s);' % (R(d), ea))
            elif op == 0xc0: E('%s = (uint32_t)(int8_t)rd8(c, %s);' % (R(d), ea))
            elif op == 0x88: E('%s = rd16(c, %s);' % (R(d), ea))
            elif op == 0xc8: E('%s = (uint32_t)(int16_t)rd16(c, %s);' % (R(d), ea))
            elif op == 0x90: E('%s = rd32(c, %s);' % (R(d), ea))
            elif op in (0x82, 0xc2): E('wr8(c, %s, %s);' % (ea, R(d)))
            elif op in (0x8a, 0xca): E('wr16(c, %s, %s);' % (ea, R(d)))
            elif op == 0x92: E('wr32(c, %s, %s);' % (ea, R(d)))
            elif op == 0x8c: E('%s = %s;' % (R(d), ea))
            elif op in (0x98, 0xa0, 0xb0):
                n, base = {0x98: (2, d & 0x1e), 0xa0: (3, d & 0x1c), 0xb0: (4, d & 0x1c)}[op]
                E('{ uint32_t ea = %s; %s }' % (ea, ' '.join('%s = rd32(c, burst_addr(c, ea, %d));' % (R(base + i), i) for i in range(n))))
            elif op in (0x9a, 0xa2, 0xb2):
                n, base = {0x9a: (2, d & 0x1e), 0xa2: (3, d & 0x1c), 0xb2: (4, d & 0x1c)}[op]
                E('{ uint32_t ea = %s; %s }' % (ea, ' '.join('wr32(c, burst_addr(c, ea, %d), %s);' % (i, R(base + i)) for i in range(n))))
            elif op == 0x84:
                tab = self.fn['tables'].get(a)
                if tab:
                    cases = ' '.join('case 0x%xu: goto L_%x;' % (t, t) for t in sorted(set(tab[1])) if t in self.insns)
                    E('{ uint32_t t = %s; I960_POLL(c, t); switch (t) { %s default: c->ip = t; return; } }' % (ea, cases))
                else:
                    E('c->ip = %s; return;' % ea)
            elif op == 0x85:
                E('{ uint32_t t = %s; %s = 0x%xu; c->ip = t; i960_run_fn(c); } %s' % (ea, R(d), ret, self.after_call(ret)))
            elif op == 0x86:
                E('c->cycles += 6; i960_call(c, %s, 0x%xu); %s' % (ea, ret, self.after_call(ret)))
            else:
                self.unhandled.append((a, 'mem %02x' % op)); E('i960_fatal(c, 0x%x, "mem op");' % a)
            return ln, L
        return 4, self.reg(a, w)

    def reg(self, a, w):
        op = w >> 24
        x = (w >> 7) & 15
        key = (op << 4) | x
        s1, s2 = self.src1(w), self.src2(w)
        L = []
        E = L.append
        I = lambda v: E(self.iset(a, w, v))
        simple = {
            0x580: 't2 ^ (1u << (t1 & 31))', 0x581: 't2 & t1', 0x582: 't2 & ~t1', 0x583: 't2 | (1u << (t1 & 31))',
            0x584: '~t2 & t1', 0x586: 't2 ^ t1', 0x587: 't2 | t1', 0x588: '~t2 & ~t1', 0x589: '~(t2 ^ t1)',
            0x58b: 't2 | ~t1', 0x58c: 't2 & ~(1u << (t1 & 31))', 0x58d: '~t2 | t1', 0x58e: '~t2 | ~t1',
            0x58f: '(c->ac & 2) ? (t2 | (1u << (t1 & 31))) : (t2 & ~(1u << (t1 & 31)))',
            0x590: 't2 + t1', 0x591: 't2 + t1', 0x592: 't2 - t1', 0x593: 't2 - t1',
            0x598: 't1 >= 32 ? 0 : t2 >> t1', 0x59a: 'shrdi(t2, t1)',
            0x59b: 't1 >= 32 ? ((int32_t)t2 < 0 ? 0xffffffffu : 0) : (uint32_t)((int32_t)t2 >> t1)',
            0x59c: 't1 >= 32 ? 0 : t2 << t1', 0x59d: 'rotl32(t2, t1 & 31)', 0x59e: 't1 >= 32 ? 0 : t2 << t1',
            0x701: 't2 * t1', 0x708: 't1 ? t2 % t1 : 0', 0x70b: 't1 ? t2 / t1 : 0',
            0x741: '(uint32_t)((int32_t)t2 * (int32_t)t1)', 0x748: 'remi(t2, t1)', 0x749: 'modi(t2, t1)',
            0x74b: 'divi(t2, t1)',
        }
        if key in simple:
            E('{ uint32_t t1 = %s, t2 = %s; %s }' % (s1, s2, self.iset(a, w, simple[key])))
            return L
        if key == 0x58a:
            I('~%s' % s1); return L
        if key in (0x5a0, 0x5a1):
            E('%s(c, %s, %s);' % ('cmpu' if key == 0x5a0 else 'cmps', s1, s2)); return L
        if key in (0x5a2, 0x5a3):
            E('if (!(c->ac & 4)) concmp%s(c, %s, %s);' % ('u' if key == 0x5a2 else 's', s1, s2)); return L
        if key in (0x5a4, 0x5a5, 0x5a6, 0x5a7):
            f = 'cmpu' if key in (0x5a4, 0x5a6) else 'cmps'
            E('{ uint32_t t1 = %s, t2 = %s; %s(c, t1, t2); %s }' % (s1, s2, f, self.iset(a, w, 't2 %s 1' % ('+' if key in (0x5a4, 0x5a5) else '-'))))
            return L
        if key == 0x5ac:
            E('c->ac = (c->ac & ~7u) | (scanbyte(%s, %s) ? 2 : 0);' % (s1, s2)); return L
        if key == 0x5ae:
            E('c->ac = (c->ac & ~7u) | ((%s & (1u << (%s & 31))) ? 2 : 0);' % (s2, s1)); return L
        if key == 0x5b0:
            E('{ uint32_t t1 = %s, t2 = %s; uint64_t res = (uint64_t)t2 + t1 + ((c->ac >> 1) & 1); %s '
              'c->ac &= ~3u; c->ac |= (res >> 32) & 1 ? 2 : 0; c->ac |= (((uint32_t)res ^ t1) & ((uint32_t)res ^ t2) & 0x80000000u) ? 1 : 0; }'
              % (s1, s2, self.iset(a, w, '(uint32_t)res'))); return L
        if key == 0x5b2:
            E('{ uint32_t t1 = %s, t2 = %s; uint64_t res = (uint64_t)t2 + (uint32_t)~t1 + ((c->ac >> 1) & 1); %s '
              'c->ac &= ~7u; c->ac |= (res >> 32) & 1 ? 2 : 0; c->ac |= ((t2 ^ t1) & (t2 ^ (uint32_t)res) & 0x80000000u) ? 1 : 0; }'
              % (s1, s2, self.iset(a, w, '(uint32_t)res'))); return L
        if key in (0x5cc, 0x5dc, 0x5ec, 0x5fc):
            n = {0x5cc: 1, 0x5dc: 2, 0x5ec: 3, 0x5fc: 4}[key]
            if n == 1:
                I(s1); return L
            d = (w >> 19) & (0x1e if n == 2 else 0x1c)
            if (w >> 11) & 1:
                E(' '.join('%s = %du;' % (R(d + i), w & 31) for i in range(n)))
            else:
                s = w & 31
                E('{ uint32_t %s; %s }' % (', '.join('v%d = %s' % (i, R(s + i)) for i in range(n)),
                                          ' '.join('%s = v%d;' % (R(d + i), i) for i in range(n))))
            return L
        if key == 0x600:
            E('i960_synmov(c, %s, %s);' % (s1, s2)); return L
        if key == 0x602:
            E('if (i960_synmovq(c, %s, %s)) return;' % (s1, s2)); return L
        if key in (0x640, 0x641):
            E('{ uint32_t t1 = %s, res = 0xffffffffu; c->ac &= ~7u; for (int i = 31; i >= 0; i--) if (%s(t1 & (1u << i))) { c->ac |= 2; res = (uint32_t)i; break; } %s }'
              % (s1, '!' if key == 0x640 else '', self.iset(a, w, 'res'))); return L
        if key == 0x644:
            E('{ uint32_t t1 = %s; %s c->ac &= 0xfff8u; if ((t1 & 0xff) < 0x30 || (t1 & 0xff) > 0x39) c->ac |= 2; }' % (s1, self.iset(a, w, 't1'))); return L
        if key == 0x645:
            E('{ uint32_t t1 = %s, t2 = %s, old = c->ac; c->ac = (c->ac & ~t1) | (t2 & t1); %s }' % (s1, s2, self.iset(a, w, 'old'))); return L
        if key == 0x655:
            E('{ uint32_t t2 = %s; %s }' % (s2, self.iset(a, w, 'i960_modpc(c, t2, %s)' % self.dst(w)))); return L
        if key == 0x660:
            E('i960_calls(c, %s, 0x%xu); %s' % (s1, a + 4, self.after_call(a + 4))); return L
        if key == 0x66d:
            E('/* flushreg: frames are always in memory */'); return L
        if key == 0x670:
            E('{ uint64_t res = (uint64_t)%s * (uint64_t)%s; %s }' % (s1, s2, self.pair_set(a, w, 'res'))); return L
        if key == 0x671:
            if (w >> 12) & 1:
                src2 = '(uint64_t)%du' % ((w >> 14) & 31)
            else:
                s = (w >> 14) & 31
                src2 = '((uint64_t)%s | ((uint64_t)%s << 32))' % (R(s), R(s + 1))
            d = (w >> 19) & 31
            E('{ uint64_t t1 = %s, t2 = %s; uint32_t q = t1 ? (uint32_t)(t2 / t1) : 0, rm = t1 ? (uint32_t)(t2 %% t1) : 0; %s = rm; %s = q; }'
              % (s1, src2, R(d), R(d + 1))); return L
        if key == 0x674:
            E(self.fset(a, w, '(double)(int32_t)%s' % s1)); return L
        if key == 0x675:
            E(self.fset(a, w, '(double)(int32_t)%s' % s1, True)); return L
        if key in (0x676, 0x677):
            p = key == 0x676
            E(self.fset(a, w, '%s * pow(2.0, (double)(int32_t)%s)' % (self.f2(w, p), s1), p)); return L
        # two-operand FP: (expression, pair?)
        fp2 = {0x680: ('atan2(t2f, t1f)', False), 0x681: ('t2f * log2(t1f + 1.0)', False),
               0x682: ('t2f * log2(t1f)', False), 0x683: ('fmod(t2f, t1f)', False),
               0x78b: ('t2f / t1f', False), 0x78c: ('t2f * t1f', False), 0x78d: ('t2f - t1f', False),
               0x78f: ('t2f + t1f', False),
               0x690: ('atan2(t2f, t1f)', True), 0x692: ('t2f * log2(t1f)', True),
               0x79b: ('t2f / t1f', True), 0x79c: ('t2f * t1f', True), 0x79d: ('t2f - t1f', True),
               0x79f: ('t2f + t1f', True)}
        fp1 = {0x688: ('sqrt(t1f)', False), 0x689: ('pow(2.0, t1f) - 1.0', False), 0x68a: ('logb(t1f)', False),
               0x68b: ('rnd(c, t1f)', False), 0x68c: ('sin(t1f)', False), 0x68d: ('cos(t1f)', False),
               0x68e: ('tan(t1f)', False),
               0x698: ('sqrt(t1f)', True), 0x699: ('pow(2.0, t1f) - 1.0', True), 0x69a: ('logb(t1f)', True),
               0x69b: ('rnd(c, t1f)', True), 0x69c: ('sin(t1f)', True), 0x69d: ('cos(t1f)', True),
               0x69e: ('tan(t1f)', True)}
        if key in fp2:
            ex, p = fp2[key]
            E('{ double t1f = %s, t2f = %s; %s }' % (self.f1(w, p), self.f2(w, p), self.fset(a, w, ex, p)))
            return L
        if key in fp1:
            ex, p = fp1[key]
            E('{ double t1f = %s; %s }' % (self.f1(w, p), self.fset(a, w, ex, p)))
            return L
        if key in (0x685, 0x695):
            p = key == 0x695
            E('{ double t1f = %s, t2f = %s; cmpd(c, t1f, t2f); }' % (self.f1(w, p), self.f2(w, p))); return L
        if key == 0x6c0:
            I('(uint32_t)d2i32(rnd(c, %s))' % self.f1(w)); return L
        if key == 0x6c1:
            E('{ uint64_t res = (uint64_t)d2i64(rnd(c, %s)); %s }' % (self.f1(w), self.pair_set(a, w, 'res'))); return L
        if key == 0x6c2:
            I('(uint32_t)d2i32(trunc(%s))' % self.f1(w)); return L
        if key == 0x6c3:
            E('{ uint64_t res = (uint64_t)d2i64(trunc(%s)); %s }' % (self.f1(w), self.pair_set(a, w, 'res'))); return L
        if key == 0x6c9:
            E(self.fset(a, w, self.f1(w))); return L
        if key == 0x6d9:
            E(self.fset(a, w, self.f1(w, True), True)); return L
        if key in (0x6e1, 0x6e9):
            E('i960_movre(c, 0x%xu);' % w); return L
        if key == 0x6e2:
            E('{ double t1f = %s, t2f = %s; %s }' % (self.f1(w, True), self.f2(w, True),
                                                    self.fset(a, w, 't2f >= 0.0 ? fabs(t1f) : -fabs(t1f)', True))); return L
        self.unhandled.append((a, 'reg %03x' % key))
        return ['i960_fatal(c, 0x%x, "unhandled reg op %03x");' % (a, key)]

    def pair_set(self, a, w, v):
        if (w >> 13) & 1:
            return 'i960_fatal(c, 0x%x, "pair set on literal");' % a
        d = (w >> 19) & 31
        return '%s = (uint32_t)%s; %s = (uint32_t)(%s >> 32);' % (R(d), v, R(d + 1), v)

    # ---------- whole function ----------
    def emit(self):
        e = self.entry
        name = 'F_%08x' % e
        entries = sorted({e} | (self.fn['resumes'] & self.insns))
        o = self.out
        o.append('void %s(I960 *c)\n{' % name)
        o.append('    switch (c->ip) {')
        for x in entries:
            o.append('    case 0x%xu: goto L_%x;' % (x, x))
        o.append('    default: i960_bad_entry(c, 0x%xu); return;\n    }' % e)
        addrs = self.fn['insns']
        for i, a in enumerate(addrs):
            ln, body = self.insn(a)
            o.append('L_%x:' % a)
            for l in PATCHES.get(a, ()):
                for t in re.findall(r'goto L_([0-9a-f]+)', l):
                    if int(t, 16) not in self.insns:
                        raise SystemExit('patch at %x jumps to %s, not in function %x' % (a, t, e))
                o.append('    ' + l)
            o.append('    c->cycles++;')
            for l in body:
                # stage 7 (see _STAGE7): the stage number, and the racing line table 0x21F440[stage]
                if not PLAIN: l = l.replace('rd32(c, 0x517ae0u)', 'm2_stage_rd(c)')
                if MANX_TWIN:   # --manx-twin: every read of the cabinet byte (Game Assignments; 1 = Twin) sees a Twin
                    l = l.replace('rd8(c, 0x51405au)', '1u /* cabinet: Twin */')
                if DX_TWIN_ENGINE and self.entry in DX_ENGINE_FUNCS:   # --dx-twin-engine: these see a Twin cabinet
                    l = l.replace('rd32(c, 0x518f24u)', '0u /* cabinet flag read as Twin: engine on the main board */')
                if not PLAIN: l = re.sub(r'rd32\(c, \(0x21f440u \+ \(c->r\[(\d+)\] << 2\)\)\)',
                           r'm2_stage7_path(c, rd32(c, (0x21f440u + (c->r[\1] << 2))))', l)
                o.append('    ' + l)
            nxt = a + ln
            if i + 1 < len(addrs) and addrs[i + 1] == nxt:
                continue
            # end of a straight run: the next address isn't in this function
            o.append('    c->ip = 0x%xu; return;' % nxt)
        o.append('}')
        return name, entries


HEADER = r'''/* Generated by tools/i960recomp.py from the game's i960 program. Do not edit. */
#include <math.h>
#include "i960.h"
#include "i960_ops.h"

extern int m2_max_detail, m2_inf_draw;   /* --max-detail / graphics menu (src/board/model2.c) */
extern float m2_cull_x;   /* widescreen: scale of the sideways frustum test (src/board/model2.c) */
extern int m2_onboard_rider, m2_hide_head, m2_skip_part, m2_part_n, m2geo_onboard_frame, m2geo_rider_motion, m2geo_rider_blend;
uint32_t m2_hands_tab(uint32_t p);   /* Manx TT ONBOARD RIDER option (src/board/model2.c) */
extern int m2_segal_unlocked, m2_segal_done;   /* settings menu option SEGAL (src/ui/menu.c) */
uint32_t m2_stage_rd(I960 *c); int m2_stage7(I960 *c); uint32_t m2_stage7_list(void); int m2_stage7_skip(I960 *c, uint32_t sec); uint32_t m2_stage7_sections(void); uint32_t m2_stage7_grid(int b); uint32_t m2_stage7_path(I960 *c, uint32_t v); void m2_stage7_wall(I960 *c, uint32_t racer, int rear);   /* stage 7 (src/board/manx.c) */
extern int m2_alt_color;   /* settings menu option BIKE COLOR */

'''


PLAIN = False   # --plain: no Twin-port patches or stage 7 rewrites (another program, e.g. Motor Raid DX)
# --dx-twin-engine (Motor Raid DX program): its engine-sound functions read the cabinet flag 0x518F24 and, on a Deluxe
# cabinet, send the engine to the Deluxe (Model 1) sound board ("AD 77/75/76"); on a Twin they send Motor Raid's own
# engine to the main sound board ("A3 70/75", "A2 70/71/75"). With this option only these functions see a Twin.
DX_TWIN_ENGINE = False
MANX_TWIN = False   # --manx-twin (Manx TT): the program runs a Twin cabinet (no drive board, no Deluxe sound board)
DX_ENGINE_FUNCS = {0x11440, 0x11560, 0x11650, 0x116f0}
# --dx-port (Motor Raid DX program): the _MAX_DETAIL patches at their DX addresses, found by matching code
# windows against the Twin program (same instructions; embedded addresses differ: stage 0x517B20, object count table
# 0x2441C, progress 0x577E58, polygon counter 0x518FC0). The Twin's trackside-row budget tests (0x216D74, 0x2169E8)
# have no counterpart in DX: its row loops don't test the polygon counter.
_MAX_DETAIL_DX = {
    0x216308: ['if (m2_inf_draw && c->r[9]) { uint32_t n = c->r[9]; c->r[10] = 0x7fffffffu; c->r[29] = n / 2; c->r[23] = n - 1 - n / 2; }'],
    0x201850: ['if (m2_max_detail) goto L_201854;'],
    0x2032F4: ['if (m2_max_detail) { wr32(c, c->r[12] + 0x350u, 1u); c->r[3] = 0; goto L_2033ec; }'],
    0x2499C: ['if (m2_inf_draw) { uint32_t n = rd32(c, 0x2441cu + (c->r[16] << 4)); if (n) c->r[20] = n / 2; }'],
    0x24A1C: ['if (m2_inf_draw) { uint32_t n = rd32(c, c->r[4]); if (n) c->r[20] = n / 2; }'],
    0x24A40: ['if (m2_inf_draw) { uint32_t n = rd32(c, 0x2441cu + (c->r[23] << 4)); if (n) c->r[20] = n - 1 - n / 2; }'],
    0x24AC4: ['if (m2_inf_draw) { uint32_t n = rd32(c, c->r[4]); if (n) c->r[20] = n - 1 - n / 2; }'],
    0x8538: ['if (m2_inf_draw) goto L_8544;'],
    0x7388: ['if (m2_inf_draw) goto L_7390;'],
    0x744C: ['if (m2_inf_draw) goto L_7454;'],
    0x7FB4: ['if (m2_inf_draw && ((int32_t)c->r[21] < (int32_t)c->r[22] || (int32_t)c->r[21] > (int32_t)c->r[23])) goto L_7fd0;'],
    0x82E4: ['if (m2_inf_draw) goto L_82f4;'],
    0x8738: ['if (m2_inf_draw) goto L_8740;'],
    0x9386C: ['if (m2_inf_draw) goto L_93878;'],
    0x50FA0: ['if (m2_inf_draw) goto L_50fac;'],
}
# --manx (Manx TT rev D program, with --plain): the "keep your feet on the pedals" voice and its stop are not called
# (user's choice; the Deluxe cabinet's pedal sensor is not emulated)
_MANX = {
    0x3BDA4: ['c->cycles++; goto L_3bda8;'],
    0x3BE2C: ['c->cycles++; goto L_3be30;'],
    # graphics menu DRAW DISTANCE (m2_inf_draw): the course draw 0x40280 walks the course section list (table 0x401E0
    # per course: list, first, last, count) from the player's section in one direction, adding each section's polygon
    # count (model table 0xBB0C), until the total reaches r4 (1000, 1500, or 800 when 0x513FED = 19) or count sections
    # are drawn. No polygon limit: every section once.
    0x40300: ['if (m2_inf_draw) c->r[4] = 0x7fffffffu;'],
    # racers (loop 0x300FC): the TGP gives the distance to each racer; distance / 32 picks the detail level through the
    # jump table 0x3019C (0: g1 0 g2 0, 1: 0 1, 2-5: 1 2, 6-15: 2 2, 16-63: 2 4) passed to the racer's draw handler
    # (table 0x30000); past 63 the racer is not drawn (0x30B08). DETAIL (m2_max_detail): level 0 at every distance;
    # DRAW DISTANCE: racers past 63 drawn at the farthest level. A negative distance (the camera's own racer in the
    # on-bike view, measured -1) also fails the game's unsigned test and stays undrawn: neither option touches a
    # negative one (DETAIL used to make it 0, which drew the attract demo's own rider whole, head too, in the on-bike view)
    0x3018C: ['m2_hide_head = 0;',
              'if (m2_onboard_rider && c->r[4] == (uint32_t)(int8_t)rd8(c, 0x531e80u) && rd8(c, 0x5bba5bu + c->r[4] * 52u) == 0u && rd32(c, 0x57888cu + rd32(c, 0x5bbbe8u) * 0x68u) == 2u) { c->r[20] = 0; m2_hide_head = 1; m2geo_onboard_frame = 1; m2geo_rider_motion = rd8(c, 0x579670u); m2geo_rider_blend = rd8(c, 0x57967cu); }',
              'else if (m2_max_detail && (int32_t)c->r[20] >= 0) c->r[20] = 0; else if (m2_inf_draw && (int32_t)c->r[20] > 0x3f) c->r[20] = 0x3fu;'],
    # T.T. Course crowd (0x67CE0, once per crowd member): the TGP gives its distance (command 0x31806363 at 0x67D10),
    # / 32: below 0 skipped, 0-5 near, 6-32 far (0x68074), past 32 (about 1,050 units) skipped (0x67D74 -> 0x68320),
    # so never put on the draw list 0x5BD600 (measured: no crowd object, model 0x83DC50, past 1,292 units with DRAW
    # DISTANCE on). DRAW DISTANCE: past 32 drawn at the far level, like the racers
    0x67D74: ['if (m2_inf_draw && (int32_t)c->r[20] > 32) c->r[20] = 32u;'],
    # and the crowd draw 0x68CA0 stops once the polygon counter 0x5BBBE0 passes 500 (0x68E6C, 0x69040): no limit
    0x68E6C: ['if (m2_inf_draw) c->r[28] = 0x7fffffffu;'], 0x69040: ['if (m2_inf_draw) c->r[29] = 0x7fffffffu;'],
    # two more object draws (measured on Laxey Coast: no object past about 5,000 units while the course reached 11,918)
    # skip an object whose TGP distance (command 0x31806363) is 4,096 or more: 0x69E90 (model from 0x5BD0C8 list, test
    # 0x69F44 -> 0x69F48) and 0x690C0 (model 0x8B00FC, entry prog 0x13E80; tests at 0x698E0 and 0x69B9C). DRAW
    # DISTANCE: no such limit (the behind-the-camera test 0x69FA0 stays), and 0x69E90's 500-polygon stop (0x6A12C) is lifted
    0x69F48: ['if (m2_inf_draw) c->ac = (c->ac & ~7u) | 4u;'], 0x698EC: ['if (m2_inf_draw) c->ac = (c->ac & ~7u) | 4u;'],
    0x69BA8: ['if (m2_inf_draw) c->ac = (c->ac & ~7u) | 4u;'], 0x6A12C: ['if (m2_inf_draw) c->r[8] = 0x7fffffffu;'],
    # and a racer is skipped once the counter 0x5BBBDC reaches r7 (1500, or 1000 when 0x513FED = 19): never skipped
    0x3010C: ['if (m2_max_detail || m2_inf_draw) c->r[21] = 0;'],
    # ONBOARD RIDER (m2_onboard_rider): in the on-bike view (camera mode [0x57888C + camera * 0x68] = 2) the camera's
    # own racer ([0x531E80]) gets a negative distance, which the test above treats as too far: not drawn. Only while
    # playing: the player's racer is draw type 0 ([0x5BBA5B + racer * 52]) in a race, 2 in the attract demos (measured);
    # the demos keep the arcade view. With the
    # option it is drawn at level 0 and the rider draw 0x58670 leaves out the head (part table 0x42920 entry 2, model
    # 0x3E1 etc.: its command word to 0x800010 and its 4 data words to 0x804000, third part in both of its paths;
    # found by hiding each part in turn)
    # (NO HEAD, m2_onboard_rider 1; with HEAD CAMERA, 2, the head is drawn and the renderer leaves it out: src/video/m2geo.c)
    0x58BA8: ['if (m2_hide_head && m2_onboard_rider == 1) goto L_58bb0;'],
    0x58BE4: ['if (m2_hide_head && m2_onboard_rider == 1) goto L_58bec;'],
    0x5A2B4: ['if (m2_hide_head && m2_onboard_rider == 1) goto L_5a2bc;'],
    0x5A2F0: ['if (m2_hide_head && m2_onboard_rider == 1) goto L_5a2f8;'],
    # in a race the player's racer is draw type 0, whose handler 0x320D0 does not draw it at all in camera modes 0-2
    # (0x32114 -> 0x32AF0); with the option it goes on to its full draw
    0x32114: ['if (m2_hide_head) goto L_32118;'],
    # in the on-bike view (camera mode 2) the camera code calls 0x49B78 every frame (0x3BAD4, g0 = the racer's speed
    # +0x1C): while byte 0x57990C is 0 and the speed is 5.0 or more it resets the player rider's motion state
    # (0x579670 motion, 0x5798E8 the motion reached, ...), so every 8 frames the riding blend in 0x4B0C0..0x4B2E0
    # starts again from the same pose (measured: motion 3, step 0x57967C 1..8, then 0x5798E8 back to 0). The arcade
    # never draws the rider there; with ONBOARD RIDER the reset is left out while playing, so the rider moves as in
    # the chase view
    0x49B80: ['{ int8_t own = (int8_t)rd8(c, 0x531e80u); if (m2_onboard_rider && own >= 0 && rd8(c, 0x5bba5bu + (uint32_t)own * 52u) == 0u) goto L_49bd8; }'],
    # which draws the rider with 0x51330 (the player's racer only, a loop over the parts in list order: the model
    # number from the list at r10, 4 bytes on per part; the lists, 0x42920 + 0x200 * row + 0x40 * column, all have the
    # head at entry 2): the third part drawn is left out, at both of its draw sites
    # steady hands (src/board/model2.c m2_hands_tab): each read of the motion table 0x45320 in the own rider's draw
    # (0x49BE0 and the routines it calls: 0x50FA0, 0x51330, 0x4D210, 0x4B680, 0x58670) is pointed at the copy
    0x4B6C8: ['c->r[16] = m2_hands_tab(c->r[16]);'], 0x4B6D4: ['c->r[23] = m2_hands_tab(c->r[23]);'],
    0x4D258: ['c->r[16] = m2_hands_tab(c->r[16]);'], 0x4D264: ['c->r[23] = m2_hands_tab(c->r[23]);'],
    0x50FC0: ['c->r[18] = m2_hands_tab(c->r[18]);'], 0x50FCC: ['c->r[16] = m2_hands_tab(c->r[16]);'],
    0x51374: ['c->r[20] = m2_hands_tab(c->r[20]);'], 0x5869C: ['c->r[22] = m2_hands_tab(c->r[22]);'],
    0x51330: ['m2_part_n = 0;'],
    # transitions (0x51330, called at 0x4B288 while a motion change blends over 8 steps, weights 0x454E0): the
    # angle change of each part (target record minus the pose being left) is set to zero for parts 0, 1 and 8-10
    # (their slots 0x579690-0x5796A4 and 0x579730-0x579758, at 0x514A0-0x514D4, and the same in its set-up 0x50FA0
    # at 0x511C8-0x511FC), so those keep the old pose through
    # the blend and snap to the new one when the plain draw 0x58670 takes over (measured: the forearms, models
    # 0x81D689 / 0x81D92F, turned 30-40 degrees on that frame). For the own rider in the on-bike view with ONBOARD
    # RIDER (the user's choice) every part blends
    0x514A0: ['if (m2_hide_head == 1) goto L_514d8;'], 0x511C8: ['if (m2_hide_head == 1) goto L_51200;'],
    0x51888: ['m2_skip_part = m2_hide_head && m2_onboard_rider == 1 && m2_part_n == 2; m2_part_n++; if (m2_skip_part) goto L_51890;'],
    0x5193C: ['if (m2_skip_part) goto L_51944;'],
    0x51C18: ['m2_skip_part = m2_hide_head && m2_onboard_rider == 1 && m2_part_n == 2; m2_part_n++; if (m2_skip_part) goto L_51c20;'],
    0x51CCC: ['if (m2_skip_part) goto L_51cd4;'],
}
# --manx-feel (needs Motor Raid: its handling, user's choices): the slide fades with a 0.35 s time constant (60 Hz)
# instead of dropping to 0 (0x3F650), and the player camera aims along the direction of travel from the last two
# positions (after 0x37B9C loads the camera heading)
_MANX_FEEL = {
    0x3F650: ['c->cycles++; c->r[23] = f2u(u2f(c->r[23]) * 0.95352f); goto L_3f654;'],
    0x37B9C: ['c->cycles++; c->cycles += 3; c->r[20] = rd32(c, (c->r[31] + 0xb4u));',
              'if (c->r[12] == 0x578830u) {',
              '    float dx = u2f(rd32(c, 0x578910u)) - u2f(rd32(c, 0x57891cu)), dz = u2f(rd32(c, 0x578918u)) - u2f(rd32(c, 0x578924u));',
              '    if (dx * dx + dz * dz > 0.25f) {',
              '        float h = u2f(rd32(c, 0x578a30u)), t = atan2f(-dx, dz) - h;',
              '        t = t - 6.2831853f * floorf((t + 3.14159265f) / 6.2831853f);',
              '        c->r[20] = f2u(h + t);',
              '    }',
              '}',
              'goto L_37ba0;'],
}
# The settings-menu options at their DX addresses (same matching; settings RAM is the Twin's + 0x30)
_PORT_DX = dict(_MAX_DETAIL_DX)
_PORT_DX.update({
    0x8D3A0: ['m2_segal_done = 0;'],
    0x8ECD4: ['if (m2_segal_unlocked && !m2_segal_done) { m2_segal_done = 1; wr32(c, c->r[16] + 0x20u, 10u); }'],
    0x8D5B4: ['if (m2_segal_unlocked) { int32_t p = c->r[20] == 6u ? 5 : (int32_t)c->r[20]; p = ((int32_t)c->r[23] <= 0 ? p + 1 : p + 5) % 6; c->r[20] = p == 5 ? 6u : (uint32_t)p; goto L_8d5e4; }'],
    0x3A614: ['if (m2_alt_color) c->r[20] |= 4u;'],
    0x29B78: ['if (m2_alt_color) c->r[20] |= 4u;'],
    0x2899C: ['{ uint32_t m = rd8(c, 0x5194f4u); if (m >= 2u && m <= 21u) c->r[20] = m - 1u; }'],
})


DAYTONA = False


def main():
    global PLAIN, DX_TWIN_ENGINE, MANX_TWIN
    if '--plain' in sys.argv:
        sys.argv.remove('--plain')
        PLAIN = True
        PATCHES.clear()
    if '--dx-twin-engine' in sys.argv:
        sys.argv.remove('--dx-twin-engine')
        DX_TWIN_ENGINE = True
    if '--manx' in sys.argv:   # Manx TT: its code ranges and boot entries, its patches
        sys.argv.remove('--manx')
        import i960discover
        i960discover.CODE_RANGES = ((0x400, 0x80000), (0x200000, 0x220000))
        i960discover.BOOT_ENTRIES = [0x440, 0x740, 0xb70, 0xbc0, 0xc00, 0xd10]
        PATCHES.update(_MANX)
    global DAYTONA
    if '--daytona' in sys.argv:   # Daytona USA (original Model 2): ROM 0-0x3ffff, its copy at 0x200000
        sys.argv.remove('--daytona')
        DAYTONA = True
        import i960discover
        i960discover.CODE_RANGES = ((0x400, 0x40000), (0x200000, 0x240000))
        i960discover.BOOT_ENTRIES = [0x860, 0x924, 0xe00, 0xe90, 0xeb0, 0xf60, 0xf70]
        # Daytona keeps function pointers to word-aligned code in its data tables (e.g. 0x221664 at 0x34878)
        i960discover.DATA_ALIGN = 4
        PATCHES.clear()   # the Motor Raid patches above are at Motor Raid addresses
        for a, code in _DAYTONA_DETAIL.items():   # both copies of the program (ROM 0 and RAM 0x200000)
            PATCHES[a] = code
            PATCHES[a + 0x200000] = [re.sub(r'goto L_([0-9a-f]+)', lambda m: 'goto L_%x' % (int(m.group(1), 16) + 0x200000), l)
                                     for l in code]
    if '--manx-twin' in sys.argv:
        sys.argv.remove('--manx-twin')
        MANX_TWIN = True
    if '--manx-feel' in sys.argv:
        sys.argv.remove('--manx-feel')
        PATCHES.update(_MANX_FEEL)
    if '--dx-port' in sys.argv:   # the Twin port's patches at their Motor Raid DX addresses
        sys.argv.remove('--dx-port')
        for a, code in _PORT_DX.items():
            PATCHES[a] = code
            if a >= 0x200000:   # the ROM original of the RAM copy, with its own labels
                PATCHES[a - 0x150000] = [re.sub(r'goto L_([0-9a-f]+)', lambda m: 'goto L_%x' % (int(m.group(1), 16) - 0x150000), l)
                                         for l in code]
    img = Image(open(sys.argv[1], 'rb').read())
    out_dir = sys.argv[2]
    extra = load_extra(sys.argv[3] if len(sys.argv) > 3 else None)
    funcs = discover(img, extra)
    if DAYTONA:   # 0x200000-0x23ffff holds the same program as 0-0x3ffff: every function in both copies
        for _ in range(3):
            more = sorted({e ^ 0x200000 for e in funcs if 0x400 <= (e & 0x1fffff) < 0x40000} - set(funcs))
            if not more:
                break
            extra = list(extra) + more
            funcs = discover(img, extra)
    os.makedirs(out_dir, exist_ok=True)
    names, table, unhandled = {}, {}, []
    files = []
    chunk, idx = [], 0

    def flush():
        nonlocal chunk, idx
        if not chunk:
            return
        p = os.path.join(out_dir, 'i960_%02d.c' % idx)
        with open(p, 'w', newline='\n') as f:
            f.write(HEADER)
            f.write('\n'.join(chunk) + '\n')
        files.append(p)
        chunk, idx = [], idx + 1

    count = 0
    for e in sorted(funcs):
        fe = FuncEmitter(img, e, funcs[e])
        name, entries = fe.emit()
        names[e] = name
        for x in entries:
            # prefer the function that starts at x, else the first one seen
            if x not in table or x == e:
                table[x] = name
        unhandled += fe.unhandled
        chunk.append('\n'.join(fe.out))
        count += 1
        if count % FUNCS_PER_FILE == 0:
            flush()
    flush()
    with open(os.path.join(out_dir, 'i960_table.c'), 'w', newline='\n') as f:
        f.write('/* Generated by tools/i960recomp.py. Do not edit. */\n#include "i960.h"\n')
        for n in sorted(set(table.values())):
            f.write('void %s(I960 *c);\n' % n)
        f.write('const i960_entry i960_entries[] = {\n')
        for x in sorted(table):
            f.write('    { 0x%xu, %s },\n' % (x, table[x]))
        f.write('};\nconst int i960_entry_count = %d;\n' % len(table))
    print('%d functions in %d files, %d dispatch entries, %d unhandled instructions'
          % (len(funcs), len(files), len(table), len(unhandled)))
    for a, m in unhandled[:30]:
        print('  %x: %s' % (a, m))


if __name__ == '__main__':
    main()
