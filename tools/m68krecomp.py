"""Static recompiler: 68000 sound program -> C (plus a disassembler for checking).

usage: python tools/m68krecomp.py <snd_be.bin> <out_dir> [extra_entries.txt] [--dis out.txt] [--prefix P] [--base HEX]

The image is the sound program in big-endian order, mapped at 0x600000 (--base: elsewhere, e.g. 0 for the
Model 1 sound board's program). Every reached instruction
becomes labelled C in a function per entry point; calls push the return address to the emulated
stack and returns pop it, so code that rewrites its stack still works (an unexpected return address
unwinds to the dispatcher). Condition codes are computed exactly (src/snd/m68k_ops.h).
"""
import os, struct, sys

BASE = 0x600000
FUNCS_PER_FILE = 150
SZ = {1: 'b', 2: 'w', 4: 'l'}
CC = ['t', 'f', 'hi', 'ls', 'cc', 'cs', 'ne', 'eq', 'vc', 'vs', 'pl', 'mi', 'ge', 'lt', 'gt', 'le']


def s8(v): v &= 0xff; return v - 0x100 if v & 0x80 else v
def s16(v): v &= 0xffff; return v - 0x10000 if v & 0x8000 else v
def s32(v): v &= 0xffffffff; return v - 0x100000000 if v & 0x80000000 else v


class Bad(Exception):
    pass


class Img:
    def __init__(self, data):
        self.d = data

    def ok(self, a):
        return BASE <= a < BASE + len(self.d) - 1

    def w(self, a):
        if not self.ok(a): raise Bad('fetch %x' % a)
        return struct.unpack_from('>H', self.d, a - BASE)[0]

    def l(self, a):
        return (self.w(a) << 16) | self.w(a + 2)


class EA:
    """An effective address: mode 0-7, reg 0-7, extension values, and pc of its extension words."""
    def __init__(self, mode, reg, img, pos, size):
        self.mode, self.reg, self.size = mode, reg, size
        self.ext, self.len = None, 0
        self.extpc = pos
        if mode == 5:
            self.ext = s16(img.w(pos)); self.len = 2
        elif mode == 6 or (mode == 7 and reg == 3):
            self.ext = img.w(pos); self.len = 2
        elif mode == 7 and reg == 0:
            self.ext = s16(img.w(pos)) & 0xffffff; self.len = 2
        elif mode == 7 and reg == 1:
            self.ext = img.l(pos) & 0xffffff; self.len = 4
        elif mode == 7 and reg == 2:
            self.ext = (pos + s16(img.w(pos))) & 0xffffff; self.len = 2
        elif mode == 7 and reg == 4:
            if size == 4: self.ext = img.l(pos); self.len = 4
            else:
                v = img.w(pos); self.ext = (v & 0xff) if size == 1 else v; self.len = 2
        elif mode == 7 and reg > 4:
            raise Bad('bad EA 7/%d' % reg)

    def text(self):
        m, r = self.mode, self.reg
        if m == 0: return 'd%d' % r
        if m == 1: return 'a%d' % r
        if m == 2: return '(a%d)' % r
        if m == 3: return '(a%d)+' % r
        if m == 4: return '-(a%d)' % r
        if m == 5: return '%d(a%d)' % (self.ext, r)
        if m == 6: return '%d(a%d,%s)' % (s8(self.ext), r, self.idx_text())
        if r in (0, 1): return '$%x' % self.ext
        if r == 2: return '$%x(pc)' % self.ext
        if r == 3: return '%d(pc,%s)' % (s8(self.ext), self.idx_text())
        return '#$%x' % self.ext

    def idx_text(self):
        e = self.ext
        return '%s%d.%s' % ('a' if e & 0x8000 else 'd', (e >> 12) & 7, 'l' if e & 0x800 else 'w')

    def is_reg(self): return self.mode in (0, 1)
    def is_mem(self): return not self.is_reg() and not (self.mode == 7 and self.reg == 4)

    def idx_c(self):
        e = self.ext
        reg = 'c->%s[%d]' % ('a' if e & 0x8000 else 'd', (e >> 12) & 7)
        return reg if e & 0x800 else '(uint32_t)(int32_t)(int16_t)%s' % reg

    def addr(self):
        """(pre-lines, address expression, post-lines). Side effects of -(An) are in pre, (An)+ in post."""
        m, r, sz = self.mode, self.reg, self.size
        inc = 2 if (sz == 1 and r == 7) else sz
        if m == 2: return [], 'c->a[%d]' % r, []
        if m == 3: return [], 'ea_%d' % id(self), ['c->a[%d] += %d;' % (r, inc)]
        if m == 4: return ['c->a[%d] -= %d;' % (r, inc)], 'c->a[%d]' % r, []
        if m == 5: return [], '(c->a[%d] + (uint32_t)%d)' % (r, self.ext), []
        if m == 6: return [], '(c->a[%d] + (uint32_t)%d + %s)' % (r, s8(self.ext), self.idx_c()), []
        if m == 7 and r in (0, 1, 2): return [], '0x%xu' % self.ext, []
        if m == 7 and r == 3: return [], '(0x%xu + (uint32_t)%d + %s)' % (self.extpc, s8(self.ext), self.idx_c()), []
        raise Bad('no address for EA')


def rd(sz, a): return 'mrd%d(c, %s)' % ({1: 8, 2: 16, 4: 32}[sz], a)
def wr(sz, a, v): return 'mwr%d(c, %s, %s);' % ({1: 8, 2: 16, 4: 32}[sz], a, v)
def mask(sz): return {1: '0xffu', 2: '0xffffu', 4: '0xffffffffu'}[sz]


class Access:
    """Read / write / read-modify-write code for one EA, computing the address once."""
    def __init__(self, ea):
        self.ea = ea
        self.pre, self.post, self.a = [], [], None
        if ea.is_mem():
            pre, a, post = ea.addr()
            if ea.mode == 3:
                self.pre = ['uint32_t ea_%d = c->a[%d];' % (id(ea), ea.reg)]
                self.a = 'ea_%d' % id(ea)
                self.post = post
            else:
                self.pre = pre + ['uint32_t ea_%d = %s;' % (id(ea), a)]
                self.a = 'ea_%d' % id(ea)

    def read(self, sz):
        e = self.ea
        if e.mode == 0: return '(c->d[%d] & %s)' % (e.reg, mask(sz))
        if e.mode == 1: return '(c->a[%d] & %s)' % (e.reg, mask(sz))
        if e.mode == 7 and e.reg == 4: return '0x%xu' % (e.ext & int(mask(sz)[:-1], 16))
        return rd(sz, self.a)

    def write(self, sz, v):
        e = self.ea
        if e.mode == 0:
            if sz == 4: return 'c->d[%d] = %s;' % (e.reg, v)
            return 'c->d[%d] = (c->d[%d] & ~%s) | ((%s) & %s);' % (e.reg, e.reg, mask(sz), v, mask(sz))
        if e.mode == 1: return 'c->a[%d] = %s;' % (e.reg, v if sz == 4 else 'sx(%s, %d)' % (v, sz))
        return wr(sz, self.a, v)


class Insn:
    def __init__(self, pc):
        self.pc, self.len, self.text = pc, 2, '?'
        self.kind = 'seq'     # seq, jmp, cjmp, call, ijmp, icall, ret, rte, stop, trap, bad
        self.target = None
        self.code = []
        self.cycles = 8   # rough 68000 average; MOVEM/MUL/DIV set their own


def decode(img, pc):
    """Decode one instruction into an Insn with C code (code) and control-flow info."""
    I = Insn(pc)
    op = img.w(pc)
    p = pc + 2
    C = I.code.append

    def ea(mode, reg, size):
        nonlocal p
        e = EA(mode, reg, img, p, size)
        p += e.len
        return e

    def done(text):
        I.text = text
        I.len = p - pc
        return I

    line = op >> 12
    if line == 0:
        if op in (0x003c, 0x007c, 0x023c, 0x027c, 0x0a3c, 0x0a7c):
            imm = img.w(p); p += 2
            o = {0x00: '|', 0x02: '&', 0x0a: '^'}[op >> 8]
            if op & 0x40:
                C('m68k_set_sr(c, (c->sr %s 0x%xu) & 0xa71fu);' % (o, imm))
                return done('%si #$%x,sr' % ({'|': 'or', '&': 'and', '^': 'eor'}[o], imm))
            C('c->sr = (c->sr & 0xff00u) | ((c->sr %s 0x%xu) & 0x1fu);' % (o, imm & 0xff))
            return done('%si #$%x,ccr' % ({'|': 'or', '&': 'and', '^': 'eor'}[o], imm & 0xff))
        if op & 0x100 or (op >> 8) == 0x08:
            mode, reg = (op >> 3) & 7, op & 7
            if op & 0x100 and mode == 1:   # MOVEP
                dn, an, opm = (op >> 9) & 7, reg, (op >> 6) & 3
                d = s16(img.w(p)); p += 2
                a = '(c->a[%d] + (uint32_t)%d)' % (an, d)
                if opm == 0: C('c->d[%d] = (c->d[%d] & 0xffff0000u) | (mrd8(c, %s) << 8) | mrd8(c, %s + 2);' % (dn, dn, a, a))
                elif opm == 1: C('c->d[%d] = (mrd8(c, %s) << 24) | (mrd8(c, %s + 2) << 16) | (mrd8(c, %s + 4) << 8) | mrd8(c, %s + 6);' % (dn, a, a, a, a))
                elif opm == 2: C('mwr8(c, %s, c->d[%d] >> 8); mwr8(c, %s + 2, c->d[%d]);' % (a, dn, a, dn))
                else: C('mwr8(c, %s, c->d[%d] >> 24); mwr8(c, %s + 2, c->d[%d] >> 16); mwr8(c, %s + 4, c->d[%d] >> 8); mwr8(c, %s + 6, c->d[%d]);' % (a, dn, a, dn, a, dn, a, dn))
                return done('movep')
            t = (op >> 6) & 3
            if op & 0x100: bit = 'c->d[%d]' % ((op >> 9) & 7); btxt = 'd%d' % ((op >> 9) & 7)
            else:
                b = img.w(p) & 0xff; p += 2; bit = '%du' % b; btxt = '#%d' % b
            if mode == 0:
                e = ea(mode, reg, 4)
                C('{ uint32_t m = 1u << (%s & 31); c->sr = (c->sr & ~(uint32_t)SR_Z) | ((c->d[%d] & m) ? 0 : SR_Z);' % (bit, reg))
                if t == 1: C('  c->d[%d] ^= m;' % reg)
                elif t == 2: C('  c->d[%d] &= ~m;' % reg)
                elif t == 3: C('  c->d[%d] |= m;' % reg)
                C('}')
            else:
                e = ea(mode, reg, 1)
                A = Access(e)
                C('{'); I.code += A.pre
                C('uint32_t v = %s, m = 1u << (%s & 7); c->sr = (c->sr & ~(uint32_t)SR_Z) | ((v & m) ? 0 : SR_Z);' % (A.read(1), bit))
                if t: C(A.write(1, {1: 'v ^ m', 2: 'v & ~m', 3: 'v | m'}[t]))
                I.code += A.post; C('}')
            return done('%s %s,%s' % (['btst', 'bchg', 'bclr', 'bset'][t], btxt, e.text()))
        kind = (op >> 9) & 7
        sz = {0: 1, 1: 2, 2: 4}.get((op >> 6) & 3)
        if sz is None or kind in (4, 7): raise Bad('line0 %04x' % op)
        imm = img.l(p) if sz == 4 else (img.w(p) & (0xff if sz == 1 else 0xffff)); p += 4 if sz == 4 else 2
        e = ea((op >> 3) & 7, op & 7, sz)
        A = Access(e)
        name = {0: 'ori', 1: 'andi', 2: 'subi', 3: 'addi', 5: 'eori', 6: 'cmpi'}[kind]
        C('{'); I.code += A.pre
        v = A.read(sz)
        if kind == 6: C('cmp(c, 0x%xu, %s, %d);' % (imm, v, sz))
        else:
            expr = {0: 'logic(c, %s | 0x%xu, %d)', 1: 'logic(c, %s & 0x%xu, %d)', 5: 'logic(c, %s ^ 0x%xu, %d)',
                    2: 'sub(c, 0x%2$xu, %1$s, %3$d)', 3: 'add(c, 0x%2$xu, %1$s, %3$d)'}[kind]
            if kind in (2, 3):
                expr = '%s(c, 0x%xu, %s, %d)' % ('sub' if kind == 2 else 'add', imm, v, sz)
            else:
                expr = expr % (v, imm, sz)
            C(A.write(sz, expr))
        I.code += A.post; C('}')
        return done('%s.%s #$%x,%s' % (name, SZ[sz], imm, e.text()))

    if line in (1, 2, 3):   # MOVE / MOVEA
        sz = {1: 1, 3: 2, 2: 4}[line]
        src = ea((op >> 3) & 7, op & 7, sz)
        dmode, dreg = (op >> 6) & 7, (op >> 9) & 7
        dst = ea(dmode, dreg, sz)
        As, Ad = Access(src), Access(dst)
        C('{'); I.code += As.pre
        C('uint32_t v = %s;' % As.read(sz)); I.code += As.post
        I.code += Ad.pre
        if dmode == 1: C('c->a[%d] = %s;' % (dreg, 'v' if sz == 4 else 'sx(v, %d)' % sz))
        else: C('nz(c, v, %d);' % sz); C(Ad.write(sz, 'v'))
        I.code += Ad.post; C('}')
        return done('move%s.%s %s,%s' % ('a' if dmode == 1 else '', SZ[sz], src.text(), dst.text()))

    if line == 4:
        mode, reg = (op >> 3) & 7, op & 7
        if op == 0x4e71: return done('nop')
        if op == 0x4e75: I.kind = 'ret'; return done('rts')
        if op == 0x4e73: I.kind = 'rte'; return done('rte')
        if op == 0x4e77: I.kind = 'rtr'; return done('rtr')
        if op == 0x4e70: return done('reset')
        if op == 0x4e72:
            imm = img.w(p); p += 2; I.kind = 'stop'; I.target = imm; return done('stop #$%x' % imm)
        if op == 0x4e76:
            C('if (c->sr & SR_V) m68k_trap(c, 7, 0x%xu);' % (pc + 2)); return done('trapv')
        if (op & 0xfff0) == 0x4e40:
            I.kind = 'trap'; I.target = 32 + (op & 15); return done('trap #%d' % (op & 15))
        if (op & 0xfff8) == 0x4e50:
            d = s16(img.w(p)); p += 2
            C('c->a[7] -= 4; mwr32(c, c->a[7], c->a[%d]); c->a[%d] = c->a[7]; c->a[7] += (uint32_t)%d;' % (reg, reg, d))
            return done('link a%d,#%d' % (reg, d))
        if (op & 0xfff8) == 0x4e58:
            C('c->a[7] = c->a[%d]; c->a[%d] = mrd32(c, c->a[7]); c->a[7] += 4;' % (reg, reg)); return done('unlk a%d' % reg)
        if (op & 0xfff8) == 0x4e60: C('c->osp = c->a[%d];' % reg); return done('move a%d,usp' % reg)
        if (op & 0xfff8) == 0x4e68: C('c->a[%d] = c->osp;' % reg); return done('move usp,a%d' % reg)
        if (op & 0xffc0) in (0x4e80, 0x4ec0):
            e = ea(mode, reg, 4)
            call = (op & 0xffc0) == 0x4e80
            if e.mode == 7 and e.reg in (0, 1, 2):
                I.target = e.ext
                I.kind = 'call' if call else 'jmp'
            else:
                pre, a, post = e.addr()
                I.code += pre
                I.code.append('uint32_t tgt = %s;' % a)
                I.kind = 'icall' if call else 'ijmp'
            return done('%s %s' % ('jsr' if call else 'jmp', e.text()))
        if (op & 0xf1c0) == 0x41c0:
            e = ea(mode, reg, 4)
            pre, a, post = e.addr()
            I.code += pre + ['c->a[%d] = %s;' % ((op >> 9) & 7, a)]
            return done('lea %s,a%d' % (e.text(), (op >> 9) & 7))
        if (op & 0xf1c0) == 0x4180:
            e = ea(mode, reg, 2)
            A = Access(e)
            C('{'); I.code += A.pre
            C('int32_t b = (int16_t)%s, dv = (int16_t)c->d[%d];' % (A.read(2), (op >> 9) & 7)); I.code += A.post
            C('if (dv < 0) { c->sr |= SR_N; m68k_trap(c, 6, 0x%xu); } else if (dv > b) { c->sr &= ~(uint32_t)SR_N; m68k_trap(c, 6, 0x%xu); } }' % (p, p))
            return done('chk %s,d%d' % (e.text(), (op >> 9) & 7))
        if (op & 0xffc0) == 0x4840 and mode == 0:
            C('c->d[%d] = (c->d[%d] >> 16) | (c->d[%d] << 16); nz(c, c->d[%d], 4);' % (reg, reg, reg, reg)); return done('swap d%d' % reg)
        if (op & 0xffc0) == 0x4840:
            e = ea(mode, reg, 4); pre, a, post = e.addr()
            I.code += pre + ['{ uint32_t v = %s; c->a[7] -= 4; mwr32(c, c->a[7], v); }' % a]
            return done('pea %s' % e.text())
        if (op & 0xfff8) in (0x4880, 0x48c0):
            if op & 0x40: C('c->d[%d] = (uint32_t)(int32_t)(int16_t)c->d[%d]; nz(c, c->d[%d], 4);' % (reg, reg, reg)); return done('ext.l d%d' % reg)
            C('c->d[%d] = (c->d[%d] & 0xffff0000u) | ((uint32_t)(int16_t)(int8_t)c->d[%d] & 0xffffu); nz(c, c->d[%d], 2);' % (reg, reg, reg, reg))
            return done('ext.w d%d' % reg)
        if (op & 0xfb80) == 0x4880:   # MOVEM
            tomem = not (op & 0x400)
            sz = 4 if op & 0x40 else 2
            regs = img.w(p); p += 2
            e = ea(mode, reg, sz)
            lst = [('d', i) if i < 8 else ('a', i - 8) for i in range(16)]
            C('{')
            if e.mode == 4:   # predecrement: mask bit 0 = a7
                for i in range(16):
                    if regs & (1 << i):
                        rk, rn = lst[15 - i]
                        C('c->a[%d] -= %d; %s' % (e.reg, sz, wr(sz, 'c->a[%d]' % e.reg, 'c->%s[%d]' % (rk, rn))))
            else:
                if e.mode == 3: C('uint32_t ma = c->a[%d];' % e.reg)
                else:
                    pre, a, post = e.addr(); I.code += pre; C('uint32_t ma = %s;' % a)
                for i in range(16):
                    if regs & (1 << i):
                        rk, rn = lst[i]
                        if tomem: C(wr(sz, 'ma', 'c->%s[%d]' % (rk, rn)))
                        elif sz == 4: C('c->%s[%d] = mrd32(c, ma);' % (rk, rn))
                        else: C('c->%s[%d] = sx(mrd16(c, ma), 2);' % (rk, rn))
                        C('ma += %d;' % sz)
                if e.mode == 3: C('c->a[%d] = ma;' % e.reg)
            C('}')
            I.cycles = 8 + 4 * bin(regs).count('1')
            return done('movem.%s %s%s' % (SZ[sz], '$%04x,' % regs if tomem else '', e.text() + ('' if tomem else ',$%04x' % regs)))
        if (op & 0xffc0) == 0x40c0:
            e = ea(mode, reg, 2); A = Access(e); C('{'); I.code += A.pre; C(A.write(2, 'c->sr')); I.code += A.post; C('}')
            return done('move sr,%s' % e.text())
        if (op & 0xffc0) in (0x44c0, 0x46c0):
            e = ea(mode, reg, 2); A = Access(e); C('{'); I.code += A.pre
            if op & 0x200: C('m68k_set_sr(c, %s & 0xa71fu);' % A.read(2))
            else: C('c->sr = (c->sr & 0xff00u) | (%s & 0x1fu);' % A.read(2))
            I.code += A.post; C('}')
            return done('move %s,%s' % (e.text(), 'sr' if op & 0x200 else 'ccr'))
        if (op & 0xffc0) == 0x4800:
            e = ea(mode, reg, 1); A = Access(e); C('{'); I.code += A.pre
            C(A.write(1, 'sbcd(c, %s, 0)' % A.read(1))); I.code += A.post; C('}')
            return done('nbcd %s' % e.text())
        if op == 0x4afc: I.kind = 'trap'; I.target = 4; return done('illegal')
        if (op & 0xffc0) == 0x4ac0:
            e = ea(mode, reg, 1); A = Access(e); C('{'); I.code += A.pre
            C('uint32_t v = %s; nz(c, v, 1);' % A.read(1)); C(A.write(1, 'v | 0x80u')); I.code += A.post; C('}')
            return done('tas %s' % e.text())
        sz = {0: 1, 1: 2, 2: 4}.get((op >> 6) & 3)
        sub_op = (op >> 8) & 0xf
        if sz and sub_op in (0x0, 0x2, 0x4, 0x6, 0xa):
            e = ea(mode, reg, sz); A = Access(e); C('{'); I.code += A.pre
            v = A.read(sz)
            if sub_op == 0x0: C(A.write(sz, 'subx(c, %s, 0, %d)' % (v, sz))); n = 'negx'
            elif sub_op == 0x2: C('nz(c, 0, %d);' % sz); C(A.write(sz, '0')); n = 'clr'
            elif sub_op == 0x4: C(A.write(sz, 'sub(c, %s, 0, %d)' % (v, sz))); n = 'neg'
            elif sub_op == 0x6: C(A.write(sz, 'logic(c, ~%s, %d)' % (v, sz))); n = 'not'
            else: C('nz(c, %s, %d);' % (v, sz)); n = 'tst'
            I.code += A.post; C('}')
            return done('%s.%s %s' % (n, SZ[sz], e.text()))
        raise Bad('line4 %04x' % op)

    if line == 5:
        mode, reg = (op >> 3) & 7, op & 7
        cc = (op >> 8) & 15
        if (op >> 6) & 3 == 3:
            if mode == 1:   # DBcc
                d = s16(img.w(p)); p += 2
                I.kind = 'dbcc'; I.target = (pc + 2 + d) & 0xffffff
                C('if (!cond(c, %d)) { uint32_t w = (c->d[%d] - 1) & 0xffffu; c->d[%d] = (c->d[%d] & 0xffff0000u) | w; if (w != 0xffffu) { BRANCH; } }' % (cc, reg, reg, reg))
                return done('db%s d%d,$%x' % (CC[cc], reg, I.target))
            e = ea(mode, reg, 1); A = Access(e); C('{'); I.code += A.pre
            C(A.write(1, 'cond(c, %d) ? 0xffu : 0u' % cc)); I.code += A.post; C('}')
            return done('s%s %s' % (CC[cc], e.text()))
        sz = {0: 1, 1: 2, 2: 4}[(op >> 6) & 3]
        q = (op >> 9) & 7 or 8
        e = ea(mode, reg, sz)
        isub = op & 0x100
        if mode == 1:   # address register: whole register, no flags
            C('c->a[%d] %s= %du;' % (reg, '-' if isub else '+', q))
        else:
            A = Access(e); C('{'); I.code += A.pre
            C(A.write(sz, '%s(c, %du, %s, %d)' % ('sub' if isub else 'add', q, A.read(sz), sz))); I.code += A.post; C('}')
        return done('%sq.%s #%d,%s' % ('sub' if isub else 'add', SZ[sz], q, e.text()))

    if line == 6:
        cc = (op >> 8) & 15
        d = s8(op)
        if d == 0: d = s16(img.w(p)); p += 2
        t = (pc + 2 + d) & 0xffffff
        I.target = t
        if cc == 0: I.kind = 'jmp'; return done('bra $%x' % t)
        if cc == 1: I.kind = 'call'; return done('bsr $%x' % t)
        I.kind = 'cjmp'; I.cc = cc
        return done('b%s $%x' % (CC[cc], t))

    if line == 7:
        if op & 0x100: raise Bad('moveq %04x' % op)
        r, v = (op >> 9) & 7, s8(op) & 0xffffffff
        C('c->d[%d] = 0x%xu; nz(c, 0x%xu, 4);' % (r, v, v))
        return done('moveq #%d,d%d' % (s8(op), r))

    if line in (8, 9, 0xb, 0xc, 0xd):
        rn = (op >> 9) & 7
        opm = (op >> 6) & 7
        mode, reg = (op >> 3) & 7, op & 7
        if line in (8, 0xc) and opm in (3, 7):   # DIVU/DIVS, MULU/MULS
            e = ea(mode, reg, 2); A = Access(e); C('{'); I.code += A.pre
            v = A.read(2)
            if line == 8:
                C('if (!%s(c, &c->d[%d], %s)) m68k_trap(c, 5, 0x%xu);' % ('divu' if opm == 3 else 'divs', rn, v, p))
                n = 'divu' if opm == 3 else 'divs'; I.cycles = 140
            elif opm == 3:
                C('c->d[%d] = (c->d[%d] & 0xffffu) * %s; nz(c, c->d[%d], 4);' % (rn, rn, v, rn)); n = 'mulu'; I.cycles = 70
            else:
                C('c->d[%d] = (uint32_t)((int32_t)(int16_t)c->d[%d] * (int32_t)(int16_t)%s); nz(c, c->d[%d], 4);' % (rn, rn, v, rn)); n = 'muls'; I.cycles = 70
            I.code += A.post; C('}')
            return done('%s %s,d%d' % (n, e.text(), rn))
        if line in (8, 0xc) and opm == 4 and mode in (0, 1):   # SBCD / ABCD
            f = 'sbcd' if line == 8 else 'abcd'
            if mode == 0: C('c->d[%d] = (c->d[%d] & ~0xffu) | %s(c, c->d[%d] & 0xffu, c->d[%d] & 0xffu);' % (rn, rn, f, reg, rn))
            else:
                ia = 2 if reg == 7 else 1; ja = 2 if rn == 7 else 1
                C('{ c->a[%d] -= %d; uint32_t s = mrd8(c, c->a[%d]); c->a[%d] -= %d; mwr8(c, c->a[%d], %s(c, s, mrd8(c, c->a[%d]))); }' % (reg, ia, reg, rn, ja, rn, f, rn))
            return done(f)
        if line == 0xc and opm in (5, 6) and mode in (0, 1):   # EXG
            if opm == 5 and mode == 0: a_, b_ = 'c->d[%d]' % rn, 'c->d[%d]' % reg
            elif opm == 5: a_, b_ = 'c->a[%d]' % rn, 'c->a[%d]' % reg
            else: a_, b_ = 'c->d[%d]' % rn, 'c->a[%d]' % reg
            C('{ uint32_t t = %s; %s = %s; %s = t; }' % (a_, a_, b_, b_))
            return done('exg')
        if line in (9, 0xb, 0xd) and opm in (3, 7):   # SUBA / CMPA / ADDA
            sz = 2 if opm == 3 else 4
            e = ea(mode, reg, sz); A = Access(e); C('{'); I.code += A.pre
            v = A.read(sz) if sz == 4 else 'sx(%s, 2)' % A.read(sz)
            if line == 0xb: C('cmp(c, %s, c->a[%d], 4);' % (v, rn))
            else: C('c->a[%d] %s= %s;' % (rn, '-' if line == 9 else '+', v))
            I.code += A.post; C('}')
            return done('%sa.%s %s,a%d' % ({9: 'sub', 0xb: 'cmp', 0xd: 'add'}[line], SZ[sz], e.text(), rn))
        sz = {0: 1, 1: 2, 2: 4}[opm & 3]
        if line in (9, 0xd) and opm >= 4 and mode in (0, 1):   # SUBX / ADDX
            f = 'subx' if line == 9 else 'addx'
            if mode == 0: C('{ uint32_t r = %s(c, c->d[%d], c->d[%d], %d); %s }' % (f, reg, rn, sz, Access(EA(0, rn, img, p, sz)).write(sz, 'r')))
            else:
                ia = 2 if (reg == 7 and sz == 1) else sz; ja = 2 if (rn == 7 and sz == 1) else sz
                C('{ c->a[%d] -= %d; uint32_t s = %s; c->a[%d] -= %d; %s }' % (reg, ia, rd(sz, 'c->a[%d]' % reg), rn, ja,
                                                                     wr(sz, 'c->a[%d]' % rn, '%s(c, s, %s, %d)' % (f, rd(sz, 'c->a[%d]' % rn), sz))))
            return done('%s.%s' % (f, SZ[sz]))
        if line == 0xb and opm >= 4 and mode == 1:   # CMPM
            ia = 2 if (reg == 7 and sz == 1) else sz; ja = 2 if (rn == 7 and sz == 1) else sz
            C('{ uint32_t s = %s; c->a[%d] += %d; uint32_t d = %s; c->a[%d] += %d; cmp(c, s, d, %d); }' % (
                rd(sz, 'c->a[%d]' % reg), reg, ia, rd(sz, 'c->a[%d]' % rn), rn, ja, sz))
            return done('cmpm.%s (a%d)+,(a%d)+' % (SZ[sz], reg, rn))
        e = ea(mode, reg, sz)
        A = Access(e)
        D = 'c->d[%d]' % rn
        name = {8: 'or', 9: 'sub', 0xb: 'cmp', 0xc: 'and', 0xd: 'add'}[line]
        C('{'); I.code += A.pre
        v = A.read(sz)
        dv = '(%s & %s)' % (D, mask(sz))
        if line == 0xb and opm >= 4:   # EOR Dn,<ea>
            C(A.write(sz, 'logic(c, %s ^ %s, %d)' % (v, dv, sz))); name = 'eor'
            I.code += A.post; C('}')
            return done('eor.%s d%d,%s' % (SZ[sz], rn, e.text()))
        def op2(s, d):
            return {8: 'logic(c, %s | %s, %d)' % (s, d, sz), 0xc: 'logic(c, %s & %s, %d)' % (s, d, sz),
                    9: 'sub(c, %s, %s, %d)' % (s, d, sz), 0xd: 'add(c, %s, %s, %d)' % (s, d, sz)}[line]
        Dacc = Access(EA(0, rn, img, p, sz))
        if line == 0xb: C('cmp(c, %s, %s, %d);' % (v, dv, sz))
        elif opm < 4: C(Dacc.write(sz, op2(v, dv)))
        else: C(A.write(sz, op2(dv, v)))
        I.code += A.post; C('}')
        if opm < 4: return done('%s.%s %s,d%d' % (name, SZ[sz], e.text(), rn))
        return done('%s.%s d%d,%s' % (name, SZ[sz], rn, e.text()))

    if line == 0xe:
        if (op >> 6) & 3 == 3:   # memory shift by 1, word
            t = (op >> 9) & 3; left = (op >> 8) & 1
            e = ea((op >> 3) & 7, op & 7, 2); A = Access(e); C('{'); I.code += A.pre
            C(A.write(2, 'shift(c, %d, %d, %s, 1, 2)' % (t, left, A.read(2)))); I.code += A.post; C('}')
            return done('%s%s.w %s' % (['as', 'ls', 'rox', 'ro'][t], 'l' if left else 'r', e.text()))
        sz = {0: 1, 1: 2, 2: 4}[(op >> 6) & 3]
        t = (op >> 3) & 3; left = (op >> 8) & 1; reg = op & 7; cr = (op >> 9) & 7
        cnt = '(c->d[%d] & 63u)' % cr if op & 0x20 else '%du' % (cr or 8)
        C('{ uint32_t r = shift(c, %d, %d, c->d[%d], %s, %d); %s }' % (t, left, reg, cnt, sz, Access(EA(0, reg, img, p, sz)).write(sz, 'r')))
        I.cycles = 8
        return done('%s%s.%s %s,d%d' % (['as', 'ls', 'rox', 'ro'][t], 'l' if left else 'r', SZ[sz], 'd%d' % cr if op & 0x20 else '#%d' % (cr or 8), reg))

    if line in (0xa, 0xf):
        I.kind = 'trap'; I.target = 10 if line == 0xa else 11
        return done('line%x' % line)
    raise Bad('unknown %04x' % op)


# ---------------------------------------------------------------- discovery
IMG = None   # set by discover(): prev_insn decodes backwards from the image


def prev_insn(seen, order, I):
    """The instruction physically before I, decoded from the image by address (not crawl order:
    a crawl can start right on the jmp when another jump table targets it)."""
    fallback = None
    for back in (2, 4, 6, 8, 10):
        try:
            P = decode(IMG, I.pc - back)
        except Bad:
            continue
        if P.len != back:
            continue
        # an extension word can itself decode as a short instruction: prefer the table set-ups
        if P.text.startswith('lea ') and '(pc,' in P.text: return P
        if P.text.startswith('move.w ') and '(pc,' in P.text: return P
        if fallback is None: fallback = P
    if order: return seen[order[-1]]
    return fallback


def jump_table(img, seen, order, a, I):
    """lea d8(pc,Dn.w),An / jmp (An): every instruction boundary in the table range is a target."""
    prev = prev_insn(seen, order, I)
    if prev is None: return []
    import re
    m = re.match(r'lea (-?\d+)\(pc,d(\d)\.w\),a(\d)$', prev.text)
    if not m or I.text != 'jmp (a%s)' % m.group(3):
        return offset_table(img, seen, order, I)
    base = (prev.pc + 2 + int(m.group(1))) & 0xffffff
    # the index is often masked and then shifted, so a range from the mask alone is too small:
    # decode the whole window; extra entries only become unused switch cases
    limit = 0x200
    out, x = [], base
    while x < base + limit:
        try: J = decode(img, x)
        except Bad: break
        out.append(x); x += J.len
    return out


def offset_table(img, seen, order, I):
    """move.w D1(pc,Dn.w),Dm / jmp D2(pc,Dm.w): a table of 16-bit offsets from the jmp base."""
    import re
    mj = re.match(r'jmp (-?\d+)\(pc,d(\d)\.w\)$', I.text)
    if not mj: return []
    prev = prev_insn(seen, order, I)
    if prev is None: return []
    mm = re.match(r'move\.w (-?\d+)\(pc,d(\d)\.w\),d(\d)$', prev.text)
    if not mm or mm.group(3) != mj.group(2): return []
    table = (prev.pc + 2 + int(mm.group(1))) & 0xffffff
    base = (I.pc + 2 + int(mj.group(1))) & 0xffffff
    count = 64
    for q in reversed(order[-5:-1]):
        mc = re.match(r'cmpi\.[bw] #\$([0-9a-f]+),d(\d)$', seen[q].text)
        if mc: count = int(mc.group(1), 16); break
    out = []
    for i in range(count):
        try: off = s16(img.w(table + 2 * i))
        except Bad: break
        t = (base + off) & 0xffffff
        if t & 1 or not img.ok(t): break
        try: decode(img, t)
        except Bad: break
        out.append(t)
    return out


def crawl_fn(img, entry):
    seen, work, calls, resumes, bad = {}, [entry], set(), set(), []
    while work:
        a = work.pop()
        order = []
        while a not in seen:
            try:
                I = decode(img, a)
            except Bad as e:
                if a in resumes: break   # padding after a call that never returns
                bad.append((a, str(e))); break
            seen[a] = I
            if I.kind == 'ijmp':
                I.table = jump_table(img, seen, order, a, I)
                work.extend(I.table)
            order.append(a)
            if I.kind in ('call', 'icall', 'trap'):
                resumes.add(a + I.len)
                if I.kind == 'call': calls.add(I.target)
            if I.kind in ('jmp', 'cjmp', 'dbcc') and I.target is not None:
                work.append(I.target)
            if I.kind in ('jmp', 'ijmp', 'ret', 'rte', 'rtr'):
                break
            a += I.len
    return seen, calls, resumes, bad


def vectors(img):
    out = set()
    for i in range(1, 64):
        v = struct.unpack_from('>I', img.d, i * 4)[0] & 0xffffff
        if img.ok(v) and not v & 1: out.add(v)
    return out


def discover(img, extra):
    global IMG
    IMG = img
    funcs, todo = {}, sorted(vectors(img)) + list(extra)
    while todo:
        e = todo.pop()
        if e in funcs or not img.ok(e) or e & 1: continue
        seen, calls, resumes, bad = crawl_fn(img, e)
        funcs[e] = (seen, resumes, bad)
        todo += [c for c in calls if c not in funcs]
    return funcs


# ---------------------------------------------------------------- emission
def emit_fn(e, seen, resumes):
    addrs = sorted(seen)
    out = ['void %sS_%06x(M68K *c)\n{' % (PREFIX, e), '    switch (c->pc) {']
    entries = sorted({e} | (resumes & set(seen)))
    for x in entries:
        out.append('    case 0x%xu: goto L_%x;' % (x, x))
    out.append('    default: m68k_bad_entry(c, 0x%xu); return;\n    }' % e)

    def goto(a, t):
        if t not in seen: return 'c->pc = 0x%xu; return;' % t
        if t <= a: return 'M68K_POLL(c, 0x%xu); goto L_%x;' % (t, t)
        return 'goto L_%x;' % t

    for i, a in enumerate(addrs):
        I = seen[a]
        nxt = a + I.len
        out.append('L_%x: /* %s */' % (a, I.text))
        out.append('    c->cycles += %d;' % I.cycles)
        body = list(I.code)
        k = I.kind
        if k == 'dbcc':
            body = [l.replace('BRANCH;', goto(a, I.target)) for l in body]
        scoped = k in ('icall', 'ijmp')   # these declare tgt: keep it in its own block
        if scoped: out.append('    {')
        out += ['    ' + l for l in body]
        if k == 'jmp': out.append('    ' + goto(a, I.target))
        elif k == 'cjmp': out.append('    if (cond(c, %d)) { %s }' % (I.cc, goto(a, I.target)))
        elif k == 'call':
            out.append('    m68k_call(c, 0x%xu, 0x%xu); if (c->pc != 0x%xu) return;' % (I.target, nxt, nxt))
        elif k == 'icall':
            out.append('    m68k_call(c, tgt, 0x%xu); if (c->pc != 0x%xu) return;' % (nxt, nxt))
        elif k == 'ijmp':
            tab = sorted({t for t in getattr(I, 'table', []) if t in seen})   # tables repeat shared handlers
            if tab:
                out.append('    switch (tgt) { %s default: c->pc = tgt; return; }' % ' '.join('case 0x%xu: goto L_%x;' % (t, t) for t in tab))
            else:
                out.append('    c->pc = tgt; return;')
        elif k == 'ret': out.append('    c->pc = mrd32(c, c->a[7]); c->a[7] += 4; return;')
        elif k == 'rtr': out.append('    c->sr = (c->sr & 0xff00u) | (mrd16(c, c->a[7]) & 0x1fu); c->a[7] += 2; c->pc = mrd32(c, c->a[7]); c->a[7] += 4; return;')
        elif k == 'rte': out.append('    m68k_rte(c); return;')
        elif k == 'stop': out.append('    m68k_stop(c, 0x%xu, 0x%xu); if (c->pc != 0x%xu) return;' % (I.target, nxt, nxt))
        elif k == 'trap': out.append('    m68k_trap(c, %d, 0x%xu); if (c->pc != 0x%xu) return;' % (I.target, nxt, nxt))
        if scoped: out.append('    }')
        if k in ('jmp', 'ijmp', 'ret', 'rte', 'rtr'):
            continue
        if i + 1 < len(addrs) and addrs[i + 1] == nxt:
            continue
        out.append('    c->pc = 0x%xu; return;' % nxt)
    out.append('}')
    return out, entries


PREFIX = ''   # --prefix: in front of every generated function name (a second sound program in one build)
HEADER = '/* Generated by tools/m68krecomp.py from the game\'s sound program. Do not edit. */\n#include "m68k.h"\n#include "m68k_ops.h"\n\n'


def main():
    args = sys.argv[1:]
    dis = None
    if '--dis' in args:
        i = args.index('--dis'); dis = args[i + 1]; del args[i:i + 2]
    global PREFIX
    if '--prefix' in args:
        i = args.index('--prefix'); PREFIX = args[i + 1]; del args[i:i + 2]
    global BASE
    if '--base' in args:
        i = args.index('--base'); BASE = int(args[i + 1], 16); del args[i:i + 2]
    img = Img(open(args[0], 'rb').read())
    out_dir = args[1]
    extra = []
    if len(args) > 2 and os.path.exists(args[2]):
        extra = [int(l.split('#')[0], 16) for l in open(args[2]) if l.split('#')[0].strip()]
    funcs = discover(img, extra)
    os.makedirs(out_dir, exist_ok=True)
    table, files, chunk, n, bads = {}, [], [], 0, []
    for e in sorted(funcs):
        seen, resumes, bad = funcs[e]
        bads += bad
        code, entries = emit_fn(e, seen, resumes)
        for x in entries:
            if x not in table or x == e: table[x] = '%sS_%06x' % (PREFIX, e)
        chunk.append('\n'.join(code))
        n += 1
        if n % FUNCS_PER_FILE == 0 or n == len(funcs):
            p = os.path.join(out_dir, 'm68k_%02d.c' % len(files))
            open(p, 'w', newline='\n').write(HEADER + '\n'.join(chunk) + '\n')
            files.append(p); chunk = []
    with open(os.path.join(out_dir, 'm68k_table.c'), 'w', newline='\n') as f:
        f.write('/* Generated by tools/m68krecomp.py. Do not edit. */\n#include "m68k.h"\n')
        for nm in sorted(set(table.values())): f.write('void %s(M68K *c);\n' % nm)
        f.write('const m68k_entry m68k_entries[] = {\n')
        for x in sorted(table): f.write('    { 0x%xu, %s },\n' % (x, table[x]))
        f.write('};\nconst int m68k_entry_count = %d;\n' % len(table))
    allins = {}
    for e, (seen, _, _) in funcs.items(): allins.update(seen)
    print('%d functions, %d instructions (%d bytes of code), %d files, %d dispatch entries, %d undecodable'
          % (len(funcs), len(allins), sum(I.len for I in allins.values()), len(files), len(table), len(bads)))
    for a, m in bads[:20]: print('  %x: %s' % (a, m))
    if dis:
        with open(dis, 'w', newline='\n') as f:
            for a in sorted(allins): f.write('%06x: %s\n' % (a, allins[a].text))


if __name__ == '__main__':
    main()
