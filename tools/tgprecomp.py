"""Static recompiler: MB86234 (TGP) microcode -> C.

usage: python tools/tgprecomp.py <microcode.bin> <out.c> [--dis out.txt]

Every program word becomes a labelled block of C, in address order, so fallthrough is natural and
indirect branches / stall resumes go through one switch. Semantics follow MAME's mb86233 core.
"""
import struct, sys

ALU_NAMES = {0x01: 'andd', 0x02: 'orad', 0x03: 'eord', 0x04: 'notd', 0x05: 'fcpd', 0x06: 'fadd',
             0x07: 'fsbd', 0x08: 'fml', 0x09: 'fmsd', 0x0a: 'fmrd', 0x0b: 'fabd', 0x0c: 'fsmd',
             0x0d: 'fspd', 0x0e: 'cxfd', 0x0f: 'cfxd', 0x10: 'fdvd', 0x11: 'fned', 0x13: 'fbad',
             0x14: 'fbsd', 0x16: 'lsrd', 0x17: 'lsld', 0x18: 'asrd', 0x19: 'asld', 0x1a: 'addd',
             0x1b: 'subd'}
POST1 = {0x01, 0x02, 0x03, 0x04, 0x0e, 0x0f, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b}
POST2_D = {0x06, 0x07, 0x0b, 0x0c, 0x10, 0x11, 0x13, 0x14}
POST2_DP = {0x09, 0x0a, 0x0d}
FPMASK = 'TGP_ZRD|TGP_SGD|TGP_CPD|TGP_OVD|TGP_DVZD'
COND_NAMES = {0x00: 'zrd', 0x01: 'ged', 0x02: 'led', 0x0a: 'gpio0', 0x0b: 'gpio1', 0x0c: 'gpio2',
              0x10: 'zc0', 0x11: 'zc1', 0x12: 'gpio3', 0x16: 'alw'}


def sext(v, bits):
    v &= (1 << bits) - 1
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


class Emitter:
    def __init__(self, words):
        self.w = words
        self.n = len(words)
        self.warn = []

    # ---- effective addresses (bank 0 uses b0/x0/i0, bank 1 uses b1/x1/i1) ----
    def ea_pre(self, r, k):
        b, x = 's->b%d' % k, 's->x%d' % k
        sel = r & 0x180
        if sel == 0:
            return '%d' % (r & 0x7f)
        if sel in (0x080, 0x100):
            return '(uint16_t)(%d + %s + %s)' % (r & 0x7f, b, x)
        sub = r & 0x60
        return {0x00: '(uint16_t)(%s + %s)' % (b, x), 0x20: '%s' % x,
                0x40: '(uint16_t)(%s + (%s & s->vsmr))' % (b, x), 0x60: '(uint16_t)(%s & s->vsmr)' % x}[sub]

    def ea_post(self, r, k):
        if not (r & 0x100):
            return []
        if not (r & 0x080):
            return ['s->x%d += s->i%d;' % (k, k)]
        return ['s->x%d += %d;' % (k, sext(r, 5))]

    # ---- registers ----
    def is_fifo(self, r):
        return (r & 0x3f) == 0x21

    def read_reg(self, r, dst, pc):
        """Lines that put register r into C variable dst. FIFO reads may stall."""
        r &= 0x3f
        if r == 0x21:
            return ['if (!tgp_fifo_in_pop(s, &%s)) { s->pc = %d; goto stall; }' % (dst, pc)]
        if 0x20 <= r < 0x30:
            return ['%s = tgp_rf_read(s, %d);' % (dst, r & 0xf)]
        m = {0x00: 's->b0', 0x01: 's->b1', 0x02: 's->x0', 0x03: 's->x1', 0x0c: 's->c0', 0x0d: 's->c1',
             0x10: 's->a', 0x11: 'gexp(s->a)', 0x12: 'gmant(s->a)', 0x13: 's->b', 0x14: 'gexp(s->b)',
             0x15: 'gmant(s->b)', 0x19: 's->d', 0x1a: 'gexp(s->d)', 0x1b: 'gmant(s->d)', 0x1c: 's->p',
             0x1d: 'gexp(s->p)', 0x1e: 'gmant(s->p)', 0x1f: 's->sft', 0x34: 's->rpc'}
        if r in m:
            return ['%s = %s;' % (dst, m[r])]
        return ['%s = 0; tgp_log_badreg(s, 0, %d, %d);' % (dst, r, pc)]

    def write_reg(self, r, v, pc):
        r &= 0x3f
        if 0x20 <= r < 0x30:
            return ['tgp_rf_write(s, %d, %s);' % (r & 0xf, v)]
        simple = {0x00: 'b0', 0x01: 'b1', 0x02: 'x0', 0x03: 'x1', 0x05: 'i0', 0x06: 'i1', 0x08: 'sp',
                  0x10: 'a', 0x13: 'b', 0x19: 'd', 0x1c: 'p', 0x1f: 'sft', 0x34: 'rpc', 0x3c: 'mask'}
        casts = {'b0': 'uint16_t', 'b1': 'uint16_t', 'x0': 'uint16_t', 'x1': 'uint16_t', 'i0': 'uint16_t',
                 'i1': 'uint16_t', 'sp': 'uint16_t', 'mask': 'uint16_t', 'sft': 'uint8_t', 'rpc': 'uint8_t'}
        if r in simple:
            f = simple[r]
            return ['s->%s = %s;' % (f, '(%s)(%s)' % (casts[f], v) if f in casts else v)]
        exps = {0x11: 'a', 0x14: 'b', 0x1a: 'd', 0x1d: 'p'}
        mants = {0x12: 'a', 0x15: 'b', 0x1b: 'd', 0x1e: 'p'}
        if r in exps:
            return ['s->%s = sexp(s->%s, %s);' % (exps[r], exps[r], v)]
        if r in mants:
            return ['s->%s = smant(s->%s, %s);' % (mants[r], mants[r], v)]
        if r == 0x0a:
            return ['s->vsm = (uint8_t)((%s) & 7); s->vsmr = (uint16_t)((8 << s->vsm) - 1);' % v]
        if r in (0x0c, 0x0d):
            k = r - 0x0c
            return ['s->c%d = (uint8_t)(%s); if (s->c%d == 1) s->st |= TGP_ZC%d; else s->st &= ~TGP_ZC%d;'
                    % (k, v, k, k, k)]
        if r == 0x0f:
            return []
        return ['tgp_log_badreg(s, 1, %d, %d);' % (r, pc)]

    # ---- memory ----
    def data_rd(self, ea):
        return 'drd(s, (uint16_t)(%s))' % ea

    def data_wr(self, ea, v):
        return 'dwr(s, (uint16_t)(%s), %s);' % (ea, v)

    # ---- ALU ----
    def alu_pre(self, alu, pc):
        """Returns (lines, cycles_extra). Leaves r1/r2/stset/stmask set like MAME's alu_pre."""
        if alu == 0:
            return []
        fp = lambda e: ['r1 = %s; stset = szfp(r1);' % e]
        it = lambda e: ['r1 = %s; stset = szint(r1);' % e]
        m = {
            0x01: it('s->d & s->a'), 0x02: it('s->d | s->a'), 0x03: it('s->d ^ s->a'), 0x04: it('~s->d'),
            0x05: ['stset = szfp(f2u(u2f(s->d) - u2f(s->a)));'],
            0x06: fp('f2u(u2f(s->d) + u2f(s->a))'), 0x07: fp('f2u(u2f(s->d) - u2f(s->a))'),
            0x08: ['r1 = f2u(u2f(s->a) * u2f(s->b));'],
            0x09: ['r1 = f2u(u2f(s->d) + u2f(s->p)); r2 = f2u(u2f(s->a) * u2f(s->b)); stset = szfp(r1);'],
            0x0a: ['r1 = f2u(u2f(s->d) - u2f(s->p)); r2 = f2u(u2f(s->a) * u2f(s->b)); stset = szfp(r1);'],
            0x0b: fp('s->d & 0x7fffffffu'), 0x0c: fp('f2u(u2f(s->d) + u2f(s->p))'),
            0x0d: ['r1 = s->p; r2 = f2u(u2f(s->a) * u2f(s->b)); stset = szfp(r1);'],
            0x0e: it('f2u((float)(int32_t)s->d)'), 0x0f: it('cfx(s)'),
            0x10: fp('f2u(u2f(s->d) / u2f(s->a))'), 0x11: fp('(s->d ? s->d ^ 0x80000000u : 0)'),
            0x13: fp('f2u(u2f(s->b) + u2f(s->a))'), 0x14: fp('f2u(u2f(s->b) - u2f(s->a))'),
            0x16: it('s->d >> (s->sft & 31)'), 0x17: it('s->d << (s->sft & 31)'),
            0x18: it('(uint32_t)((int32_t)s->d >> (s->sft & 31))'),
            0x19: it('(uint32_t)((int32_t)s->d << (s->sft & 31))'),
            0x1a: it('s->d + s->a'), 0x1b: it('s->d - s->a'),
        }
        if alu not in m:
            self.warn.append((pc, 'unhandled alu %02x' % alu))
            return ['/* unhandled alu %02x */' % alu]
        return m[alu]

    def alu_post_1(self, alu):
        if alu in POST1:
            return ['s->d = r1; s->st = (s->st & ~(%s)) | stset;' % FPMASK]
        return []

    def alu_post_2(self, alu):
        if alu == 0x05:
            return ['s->st = (s->st & ~(%s)) | stset; cyc++;' % FPMASK]
        if alu in POST2_D:
            return ['s->d = r1; s->st = (s->st & ~(%s)) | stset; cyc++;' % FPMASK]
        if alu == 0x08:
            return ['s->p = r1; cyc++;']
        if alu in POST2_DP:
            return ['s->d = r1; s->p = r2; s->st = (s->st & ~(%s)) | stset; cyc++;' % FPMASK]
        return []

    # ---- one instruction ----
    def insn(self, pc, rep_follow):
        """Returns (mnemonic, body_lines, control). control is None (fallthrough) or a branch dict."""
        op = self.w[pc]
        cls = (op >> 26) & 0x3f
        L = []
        if cls == 0x00:
            r1, r2 = op & 0x1ff, (op >> 9) & 0x1ff
            alu, sub = (op >> 21) & 0x1f, (op >> 18) & 7
            L += self.alu_pre(alu, pc)
            if sub in (0, 1, 3, 4):
                e1 = self.ea_pre(r1, 0) + (' + 0x200' if sub == 4 else '')
                e2 = self.ea_pre(r2, 1) + (' + 0x200' if sub == 3 else '')
                L.append('v1 = %s;' % self.data_rd(e1))
                L.append('v2 = %s;' % ('tgp_io_read(s, (uint16_t)(%s))' % e2 if sub in (0, 1) else self.data_rd(e2)))
                L += self.ea_post(r1, 0) + self.ea_post(r2, 1)
                L.append('s->a = v1; s->b = v2;')
            else:
                self.warn.append((pc, 'unhandled lab subop %x' % sub))
            L += self.alu_post_1(alu) + self.alu_post_2(alu)
            return 'lab/%x %03x,%03x %s' % (sub, r1, r2, ALU_NAMES.get(alu, '')), L, None
        if cls == 0x07:
            r1, r2 = op & 0x1ff, (op >> 9) & 0x1ff
            alu, sub = (op >> 21) & 0x1f, (op >> 18) & 7
            L += self.alu_pre(alu, pc)
            p1 = self.alu_post_1(alu)
            if sub in (0, 1, 2, 3, 4, 5):
                src_ea = self.ea_pre(r1, 0) + (' + 0x200' if sub == 4 else '')
                if sub in (0, 1, 3, 4):
                    L.append('v1 = %s;' % self.data_rd(src_ea))
                elif sub == 2:
                    L.append('v1 = tgp_io_read(s, (uint16_t)(%s));' % src_ea)
                else:
                    L.append('v1 = pread(s, (uint16_t)(%s));' % src_ea)
                L += self.ea_post(r1, 0) + p1
                dst_ea = self.ea_pre(r2, 1)
                if sub in (0, 1):
                    L.append('tgp_io_write(s, (uint16_t)(%s), v1);' % dst_ea)
                else:
                    L.append(self.data_wr(dst_ea + (' + 0x200' if sub == 3 else ''), 'v1'))
                L += self.ea_post(r2, 1)
                mn = 'mov/%x %03x,%03x' % (sub, r1, r2)
            elif sub == 7:
                k = r2 >> 6
                if k in (0, 1):
                    L += self.read_reg(r2, 'v1', pc) + p1
                    ea = self.ea_pre(r1, 1)
                    L.append(self.data_wr(ea, 'v1') if k == 0 else 'tgp_io_write(s, (uint16_t)(%s), v1);' % ea)
                    L += self.ea_post(r1, 1)
                elif k in (2, 3, 4):
                    ea = self.ea_pre(r1, 1) + (' + 0x200' if k == 2 else '')
                    L.append('v1 = %s;' % (self.data_rd(ea) if k != 4 else 'tgp_io_read(s, (uint16_t)(%s))' % ea))
                    L += self.ea_post(r1, 1) + p1 + self.write_reg(r2, 'v1', pc)
                elif k == 5:
                    L.append('v1 = pread(s, (uint16_t)(%s));' % self.ea_pre(r1, 0))
                    L += self.ea_post(r1, 0) + p1 + self.write_reg(r2, 'v1', pc)
                elif k == 6:
                    L += self.read_reg(r1, 'v1', pc) + p1 + self.write_reg(r2, 'v1', pc)
                else:
                    L += p1
                    self.warn.append((pc, 'unhandled mov 7/%x' % k))
                mn = 'mov/7.%x %03x,%03x' % (k, r1, r2)
            else:
                L += p1
                self.warn.append((pc, 'unhandled mov subop %x' % sub))
                mn = 'mov/%x ?' % sub
            L += self.alu_post_2(alu)
            return mn + ' ' + ALU_NAMES.get(alu, ''), L, None
        if cls == 0x0d:
            sub2 = (op >> 17) & 7
            if sub2 == 5:
                return 'stmh %x' % (op & 0xffff), ['s->m = (uint16_t)0x%x;' % (op & 0xffff)], None
            self.warn.append((pc, 'unhandled 0d/%x' % sub2))
            return '0d/%x ?' % sub2, [], None
        if cls == 0x0e:
            k = (op >> 24) & 3
            if k == 0:
                return 'lipl %06x' % (op & 0xffffff), ['s->p = (s->p & 0xff000000u) | 0x%xu;' % (op & 0xffffff)], None
            v = sext(op, 24) & 0xffffffff
            return 'li%s %x' % ('xabd'[k], v), ['s->%s = 0x%08xu;' % ('xabd'[k], v)], None
        if cls == 0x0f:
            alu, sub2 = (op >> 20) & 0x1f, (op >> 17) & 7
            L += self.alu_pre(alu, pc)
            if sub2 == 2:
                if op & 0x8000:
                    L += self.read_reg(op, 'v1', pc)
                    L.append('s->r = (uint8_t)v1;')
                    mn = 'rep reg%02x' % (op & 0x3f)
                else:
                    L.append('s->r = %d;' % (op & 0xff))
                    mn = 'rep #%d' % (op & 0xff)
                return mn, L, {'kind': 'rep'}
            if sub2 == 0:
                for bit, reg in ((4, 'a'), (8, 'b'), (16, 'd')):
                    if op & bit:
                        L.append('s->%s = 0;' % reg)
                mn = 'clr0 %x' % (op & 0x1c)
            elif sub2 in (1, 3):
                mn = ('clr1' if sub2 == 1 else 'set') + ' %x' % (op & 0xffff)
            else:
                self.warn.append((pc, 'unhandled 0f/%x' % sub2))
                mn = '0f/%x ?' % sub2
            L += self.alu_post_1(alu)
            return mn + ' ' + ALU_NAMES.get(alu, ''), L, None
        if 0x10 <= cls <= 0x1f:
            v = sext(op, 24) & 0xffffffff
            return 'ldi r%02x,%x' % ((op >> 24) & 0x3f, v), self.write_reg(op >> 24, '0x%08xu' % v, pc), None
        if cls in (0x2f, 0x3f):
            cond, sub = (op >> 20) & 0x1f, (op >> 17) & 7
            data, inv = op & 0xffff, bool(op & 0x40000000)
            ce = {0x00: '(s->st & TGP_ZRD)', 0x01: '!(s->st & TGP_SGD)', 0x02: '(s->st & (TGP_ZRD|TGP_SGD))',
                  0x0a: 's->gpio[0]', 0x0b: 's->gpio[1]', 0x0c: 's->gpio[2]', 0x10: '!(s->st & TGP_ZC0)',
                  0x11: '!(s->st & TGP_ZC1)', 0x12: 's->gpio[3]', 0x16: '1'}.get(cond)
            if ce is None:
                self.warn.append((pc, 'unhandled condition %x' % cond))
                ce = '0'
            if inv:
                ce = '!(%s)' % ce
            cname = ('!' if inv else '') + COND_NAMES.get(cond, 'c%x' % cond)
            ctr = []
            if sub < 2 and cond in (0x10, 0x11):
                k = cond - 0x10
                ctr = ['if (s->c%d != 1) { s->c%d--; if (s->c%d == 1) s->st |= TGP_ZC%d; }' % (k, k, k, k)]
            br = {'kind': 'branch', 'cond': ce, 'ctr': ctr, 'sub': sub, 'pre': [], 'target': None, 'act': []}
            if sub == 0:
                br['target'] = data; mn = 'brif %s,%03x' % (cname, data)
            elif sub in (1, 3):
                if op & 0x4000:
                    br['pre'] = self.read_reg(op, 'v1', pc); mn = '%s %s,reg%02x' % ('brul' if sub == 1 else 'bsul', cname, op & 0x3f)
                else:
                    br['pre'] = ['v1 = %s;' % self.data_rd(self.ea_pre(op, 0))] + self.ea_post(op, 0)
                    mn = '%s %s,[%03x]' % ('brul' if sub == 1 else 'bsul', cname, op & 0x1ff)
                br['target'] = 'v1'
            elif sub == 2:
                br['target'] = data; mn = 'bsif %s,%03x' % (cname, data)
            elif sub == 5:
                br['target'] = 'pop'; mn = 'rtif %s' % cname
            elif sub == 6:
                br['act'] = ['v1 = %s;' % self.data_rd(self.ea_pre(op, 0))] + self.ea_post(op, 0) + \
                    self.write_reg(op >> 9, 'v1', pc)
                mn = 'ldif %s,[%03x],r%02x' % (cname, op & 0x1ff, (op >> 9) & 0x3f)
            else:
                self.warn.append((pc, 'unhandled branch subtype %x' % sub))
                mn = 'b?%x' % sub
            if sub in (2, 3):
                br['push'] = True
            return mn, [], br
        self.warn.append((pc, 'unimplemented opcode class %02x' % cls))
        return '.word %08x' % op, [], None

    # ---- reachability (only to report warnings that matter) ----
    def reachable(self, seeds=()):
        seen, work, indirect = set(), [0] + list(seeds), []
        while work:
            pc = work.pop()
            while 0 <= pc < self.n and pc not in seen:
                seen.add(pc)
                _, _, c = self.insn(pc, False)
                if c and c['kind'] == 'branch':
                    t = c['target']
                    if isinstance(t, int):
                        work.append(t)
                    elif t == 'v1':
                        indirect.append(pc)
                    if c['cond'] == '1' and c['sub'] in (0, 1, 5):
                        break
                    if c['sub'] in (2, 3):
                        work.append(pc + 1)
                pc += 1
        return seen, indirect

    # ---- whole program ----
    def emit(self):
        reps = {pc + 1 for pc in range(self.n) if self.insn(pc, False)[2] and self.insn(pc, False)[2]['kind'] == 'rep'}
        self.warn = []
        out = []
        dis = []
        for pc in range(self.n):
            mn, body, ctl = self.insn(pc, pc in reps)
            dis.append('%03x: %08x  %s' % (pc, self.w[pc], mn))
            out.append('L_%03x: /* %s */' % (pc, mn))
            out.append('    cyc++;')
            out += ['    ' + l for l in body]
            if ctl and ctl['kind'] == 'branch':
                out += ['    ' + l for l in self.branch_code(pc, ctl, pc in reps)]
            elif pc in reps:
                out.append('    if (s->r != 1) { s->r--; goto L_%03x; }' % pc)
            if ctl and ctl['kind'] == 'rep':
                # rep skips the repeat check of its own instruction; next instruction repeats
                pass
        out.append('    s->pc = %d; goto badpc;' % self.n)
        return out, dis

    def branch_code(self, pc, c, repf):
        L = ['{']  # reads for brul/bsul/ldif happen only when the condition passes, as on the chip
        taken = []
        if c['pre']:
            taken += c['pre']
        taken += c['act']
        if c.get('push'):
            taken.append('s->pcs[3] = s->pcs[2]; s->pcs[2] = s->pcs[1]; s->pcs[1] = s->pcs[0]; s->pcs[0] = %d;' % (pc + 1))
        t = c['target']
        if t == 'pop':
            taken.append('npc = s->pcs[0]; s->pcs[0] = s->pcs[1]; s->pcs[1] = s->pcs[2]; s->pcs[2] = s->pcs[3];')
        elif t == 'v1':
            taken.append('npc = (uint16_t)v1;')
        elif isinstance(t, int):
            taken.append('npc = %d;' % t)
        else:
            taken.append('npc = %d;' % (pc + 1))
        L.append('    int ok = %s;' % c['cond'])
        L.append('    if (ok) {')
        L += ['        ' + l for l in taken]
        L.append('    } else npc = %d;' % (pc + 1))
        L += ['    ' + l for l in c['ctr']]
        if repf:
            L.append('    if (s->r != 1) { s->r--; goto L_%03x; }' % pc)
        # Direct target: plain goto. Indirect: dispatch. Budget is checked on every taken jump.
        if isinstance(t, int) and t < self.n:
            L.append('    if (npc != %d) { if (cyc >= budget) { s->pc = npc; goto out; } goto L_%03x; }' % (pc + 1, t))
        elif t in ('v1', 'pop') or isinstance(t, int):
            L.append('    if (npc != %d) { s->pc = npc; if (cyc >= budget) goto out; goto dispatch; }' % (pc + 1))
        L.append('}')
        return L


HEADER = r'''/* Generated by tools/tgprecomp.py from the game's TGP microcode. Do not edit. */
#include <math.h>
#include <string.h>
#include "tgp.h"

static inline float u2f(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static inline uint32_t f2u(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
static inline uint32_t gexp(uint32_t v) { return (v >> 23) & 0xff; }
static inline uint32_t gmant(uint32_t v) { return (v & 0x80000000u) ? (v | 0x7f800000u) : (v & 0x807fffffu); }
static inline uint32_t sexp(uint32_t v, uint32_t e) { return (v & 0x807fffffu) | ((e & 0xff) << 23); }
static inline uint32_t smant(uint32_t v, uint32_t m) { return (v & 0x7f800000u) | ((m & 0x00800000u) << 8) | (m & 0x007fffffu); }
static inline uint32_t szint(uint32_t v) { return v ? ((v & 0x80000000u) ? TGP_SGD : 0) : TGP_ZRD; }
static inline uint32_t szfp(uint32_t v) { return (v & 0x7fffffffu) ? ((v & 0x80000000u) ? TGP_SGD : 0) : TGP_ZRD; }
/* float -> int32 the way x86 cvttss2si does it: NaN / out of range give 0x80000000 */
static inline uint32_t f2i(float f) { return (f != f || f >= 2147483648.0f || f < -2147483648.0f) ? 0x80000000u : (uint32_t)(int32_t)f; }
static inline uint32_t cfx(TGP *s) {
    float f = u2f(s->d);
    switch ((s->m >> 1) & 3) {
    case 0: return f2i(roundf(f));
    case 1: return f2i(ceilf(f));
    case 2: return f2i(floorf(f));
    default: return f2i(f);
    }
}
/* data RAM: 0x000-0x0ff and 0x200-0x3ff (MAME copro_tgp_data_map) */
static inline int dmapped(uint16_t ea) { return ea < 0x100 || (ea >= 0x200 && ea < 0x400); }
static inline uint32_t drd(TGP *s, uint16_t ea) { return dmapped(ea) ? s->ram[ea] : 0; }
static inline void dwr(TGP *s, uint16_t ea, uint32_t v) { if (dmapped(ea)) s->ram[ea] = v; }
static inline uint32_t pread(TGP *s, uint16_t ea) { return ea < TGP_PROG_WORDS ? s->prog[ea] : 0; }

void tgp_reset(TGP *s)
{
    s->pc = 0; s->st = TGP_ZRC|TGP_ZRD|TGP_ZX0|TGP_ZX1|TGP_ZX2|TGP_ZC0|TGP_ZC1; s->sp = 0;
    s->a = s->b = s->d = s->p = 0;
    s->r = 1; s->rpc = 1; s->c0 = 1; s->c1 = 1;
    s->b0 = s->b1 = s->x0 = s->x1 = s->i0 = s->i1 = 0;
    s->sft = 0; s->vsm = 0; s->vsmr = 7; s->mask = 0; s->m = 1;
    memset(s->pcs, 0, sizeof s->pcs);
}

int tgp_run(TGP *s, int64_t budget)
{
    uint32_t v1 = 0, v2 = 0, r1 = 0, r2 = 0, stset = 0;
    uint16_t npc = 0;
    int64_t cyc = 0;
    int why = TGP_BUDGET;
    (void)v2; (void)r1; (void)r2; (void)stset; (void)npc;
dispatch:
    switch (s->pc) {
'''


def main():
    args = sys.argv[1:]
    dis_path = None
    seeds = []
    if '--seed' in args:  # START-END (hex, inclusive): extra entry points, e.g. a command jump table
        i = args.index('--seed'); lo, hi = (int(x, 16) for x in args[i + 1].split('-')); seeds = range(lo, hi + 1)
        del args[i:i + 2]
    if '--dis' in args:
        i = args.index('--dis'); dis_path = args[i + 1]; del args[i:i + 2]
    raw = open(args[0], 'rb').read()
    words = list(struct.unpack('<%dI' % (len(raw) // 4), raw))
    em = Emitter(words)
    body, dis = em.emit()
    reach, indirect = em.reachable(seeds)
    with open(args[1], 'w', newline='\n') as f:
        f.write(HEADER)
        for pc in range(len(words)):
            f.write('    case %d: goto L_%03x;\n' % (pc, pc))
        f.write('    default: goto badpc;\n    }\n')
        f.write('\n'.join(body) + '\n')
        f.write('stall:\n    why = TGP_STALL; goto out;\n')
        f.write('badpc:\n    why = TGP_BADPC;\n')
        f.write('out:\n    s->cycles += (uint64_t)cyc;\n    return why;\n}\n')
    if dis_path:
        with open(dis_path, 'w', newline='\n') as f:
            f.write('\n'.join(('*' if pc in reach else ' ') + l for pc, l in enumerate(dis)) + '\n')
    rw = [(pc, m) for pc, m in em.warn if pc in reach]
    print('%d words, %d reachable from reset by direct flow, %d indirect branches, %d warnings in reachable code'
          % (len(words), len(reach), len(indirect), len(rw)))
    for pc, m in rw[:40]:
        print('  %03x: %s' % (pc, m))


if __name__ == '__main__':
    main()
