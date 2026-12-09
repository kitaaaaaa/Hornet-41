"""Small Z80 disassembler (documented opcodes, CB/ED/DD/FD prefixes) for the Daytona drive board program.
usage: python tools/z80dis.py <rom> <start hex> <end hex>"""
import sys
R = ['b', 'c', 'd', 'e', 'h', 'l', '(hl)', 'a']
RP = ['bc', 'de', 'hl', 'sp']; RP2 = ['bc', 'de', 'hl', 'af']
CC = ['nz', 'z', 'nc', 'c', 'po', 'pe', 'p', 'm']
ALU = ['add a,', 'adc a,', 'sub ', 'sbc a,', 'and ', 'xor ', 'or ', 'cp ']
ROT = ['rlc', 'rrc', 'rl', 'rr', 'sla', 'sra', 'sll', 'srl']


def dis(m, pc):
    """-> (length, text, branch targets)"""
    a0 = pc
    def b():
        nonlocal pc
        v = m[pc & 0xffff]; pc += 1; return v
    def w():
        lo = b(); return lo | b() << 8
    op = b(); ix = None
    if op in (0xdd, 0xfd):
        ix = 'ix' if op == 0xdd else 'iy'; op = b()
    def r(i, d=None):
        if i == 6 and ix:
            return '(%s%+d)' % (ix, d)
        if ix and i in (4, 5):
            return ix + ('h' if i == 4 else 'l')
        return R[i]
    def hl():
        return ix or 'hl'
    def disp():
        v = b(); return v - 256 if v & 0x80 else v
    t = []
    if op == 0xcb:
        d = disp() if ix else None
        o = b(); x, y, z = o >> 6, (o >> 3) & 7, o & 7
        reg = '(%s%+d)' % (ix, d) if ix else R[z]
        s = ['%s %s' % (ROT[y], reg), 'bit %d,%s' % (y, reg), 'res %d,%s' % (y, reg), 'set %d,%s' % (y, reg)][x]
        return pc - a0, s, t
    if op == 0xed:
        o = b(); x, y, z = o >> 6, (o >> 3) & 7, o & 7
        if x == 1:
            p, q = y >> 1, y & 1
            s = {0: 'in %s,(c)' % R[y] if y != 6 else 'in (c)', 1: 'out (c),%s' % (R[y] if y != 6 else '0'),
                 2: ('sbc hl,' if not q else 'adc hl,') + RP[p], 3: None, 4: 'neg', 5: 'retn' if y != 1 else 'reti',
                 6: 'im %d' % [0, 0, 1, 2, 0, 0, 1, 2][y], 7: ['ld i,a', 'ld r,a', 'ld a,i', 'ld a,r', 'rrd', 'rld', 'nop', 'nop'][y]}[z]
            if z == 3:
                nn = w(); s = 'ld (%04x),%s' % (nn, RP[p]) if not q else 'ld %s,(%04x)' % (RP[p], nn)
            return pc - a0, s, t
        if x == 2 and z <= 3 and y >= 4:
            return pc - a0, [['ldi', 'cpi', 'ini', 'outi'], ['ldd', 'cpd', 'ind', 'outd'], ['ldir', 'cpir', 'inir', 'otir'], ['lddr', 'cpdr', 'indr', 'otdr']][y - 4][z], t
        return pc - a0, 'ed %02x' % o, t
    x, y, z = op >> 6, (op >> 3) & 7, op & 7
    p, q = y >> 1, y & 1
    rp = lambda i: hl() if i == 2 else RP[i]
    if x == 0:
        if z == 0:
            if y == 0: s = 'nop'
            elif y == 1: s = "ex af,af'"
            else:
                d = disp(); tg = (pc + d) & 0xffff; t.append(tg)
                s = ['djnz', 'jr', 'jr nz,', 'jr z,', 'jr nc,', 'jr c,'][y - 2] + ' %04x' % tg
                s = s.replace(', ', ',')
        elif z == 1: s = 'ld %s,%04x' % (rp(p), w()) if not q else 'add %s,%s' % (hl(), rp(p))
        elif z == 2:
            if p < 2: s = ('ld (%s),a' if not q else 'ld a,(%s)') % RP[p]
            else:
                nn = w(); s = ['ld (%04x),%s' % (nn, hl()), 'ld %s,(%04x)' % (hl(), nn), 'ld (%04x),a' % nn, 'ld a,(%04x)' % nn][(p - 2) * 2 + q]
        elif z == 3: s = ('inc ' if not q else 'dec ') + rp(p)
        elif z in (4, 5):
            d = disp() if (ix and y == 6) else None
            s = ('inc ' if z == 4 else 'dec ') + r(y, d)
        elif z == 6:
            d = disp() if (ix and y == 6) else None
            s = 'ld %s,%02x' % (r(y, d), b())
        else: s = ['rlca', 'rrca', 'rla', 'rra', 'daa', 'cpl', 'scf', 'ccf'][y]
    elif x == 1:
        if op == 0x76: s = 'halt'
        else:
            d = disp() if (ix and (y == 6 or z == 6)) else None
            dst = r(y, d) if not (ix and z == 6) else R[y]
            src = r(z, d) if not (ix and y == 6) else R[z]
            s = 'ld %s,%s' % (dst, src)
    elif x == 2:
        d = disp() if (ix and z == 6) else None
        s = ALU[y] + r(z, d)
    else:
        if z == 0: s = 'ret ' + CC[y]
        elif z == 1:
            if not q: s = 'pop ' + (hl() if p == 2 else RP2[p])
            else: s = ['ret', 'exx', 'jp (%s)' % hl(), 'ld sp,%s' % hl()][p]
        elif z == 2: nn = w(); t.append(nn); s = 'jp %s,%04x' % (CC[y], nn)
        elif z == 3:
            if y == 0: nn = w(); t.append(nn); s = 'jp %04x' % nn
            elif y == 2: s = 'out (%02x),a' % b()
            elif y == 3: s = 'in a,(%02x)' % b()
            else: s = ['', '', '', '', 'ex (sp),%s' % hl(), 'ex de,hl', 'di', 'ei'][y]
        elif z == 4: nn = w(); t.append(nn); s = 'call %s,%04x' % (CC[y], nn)
        elif z == 5:
            if not q: s = 'push ' + (hl() if p == 2 else RP2[p])
            else: nn = w(); t.append(nn); s = 'call %04x' % nn
        elif z == 6: s = ALU[y] + '%02x' % b()
        else: t.append(y * 8); s = 'rst %02x' % (y * 8)
    return pc - a0, s, t


if __name__ == '__main__':
    m = open(sys.argv[1], 'rb').read()
    a, e = int(sys.argv[2], 16), int(sys.argv[3], 16)
    while a < e:
        n, s, _ = dis(m, a)
        print('%04x: %-12s %s' % (a, ' '.join('%02x' % m[a + i] for i in range(n)), s))
        a += n
