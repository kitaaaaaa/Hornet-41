"""i960 KA/KB disassembler (REG / COBR / CTRL / MEM formats, incl. KB floating point).

usage: python tools/i960dis.py <image> <start_hex> [count] [--base HEX]
Library: decode(image, addr) -> (length, text, info) where info has 'kind', 'target', 'op'.
"""
import struct, sys

REGN = ['pfp', 'sp', 'rip'] + ['r%d' % i for i in range(3, 16)] + ['g%d' % i for i in range(15)] + ['fp']

CTRL = {0x08: 'b', 0x09: 'call', 0x0A: 'ret', 0x0B: 'bal',
        0x10: 'bno', 0x11: 'bg', 0x12: 'be', 0x13: 'bge', 0x14: 'bl', 0x15: 'bne', 0x16: 'ble', 0x17: 'bo',
        0x18: 'faultno', 0x19: 'faultg', 0x1A: 'faulte', 0x1B: 'faultge', 0x1C: 'faultl', 0x1D: 'faultne',
        0x1E: 'faultle', 0x1F: 'faulto'}
COBR = {0x20: 'testno', 0x21: 'testg', 0x22: 'teste', 0x23: 'testge', 0x24: 'testl', 0x25: 'testne',
        0x26: 'testle', 0x27: 'testo',
        0x30: 'bbc', 0x31: 'cmpobg', 0x32: 'cmpobe', 0x33: 'cmpobge', 0x34: 'cmpobl', 0x35: 'cmpobne',
        0x36: 'cmpoble', 0x37: 'bbs', 0x38: 'cmpibno', 0x39: 'cmpibg', 0x3A: 'cmpibe', 0x3B: 'cmpibge',
        0x3C: 'cmpibl', 0x3D: 'cmpibne', 0x3E: 'cmpible', 0x3F: 'cmpibo'}
MEM = {0x80: 'ldob', 0x82: 'stob', 0x84: 'bx', 0x85: 'balx', 0x86: 'callx', 0x88: 'ldos', 0x8A: 'stos',
       0x8C: 'lda', 0x90: 'ld', 0x92: 'st', 0x98: 'ldl', 0x9A: 'stl', 0xA0: 'ldt', 0xA2: 'stt',
       0xB0: 'ldq', 0xB2: 'stq', 0xC0: 'ldib', 0xC2: 'stib', 0xC8: 'ldis', 0xCA: 'stis'}
# REG ops: name, operand pattern (s=src1, t=src2, d=dst), float-flag
REG = {
    0x580: ('notbit', 'std'), 0x581: ('and', 'std'), 0x582: ('andnot', 'std'), 0x583: ('setbit', 'std'),
    0x584: ('notand', 'std'), 0x586: ('xor', 'std'), 0x587: ('or', 'std'), 0x588: ('nor', 'std'),
    0x589: ('xnor', 'std'), 0x58A: ('not', 'sd'), 0x58B: ('ornot', 'std'), 0x58C: ('clrbit', 'std'),
    0x58D: ('notor', 'std'), 0x58E: ('nand', 'std'), 0x58F: ('alterbit', 'std'),
    0x590: ('addo', 'std'), 0x591: ('addi', 'std'), 0x592: ('subo', 'std'), 0x593: ('subi', 'std'),
    0x598: ('shro', 'std'), 0x59A: ('shrdi', 'std'), 0x59B: ('shri', 'std'), 0x59C: ('shlo', 'std'),
    0x59D: ('rotate', 'std'), 0x59E: ('shli', 'std'),
    0x5A0: ('cmpo', 'st'), 0x5A1: ('cmpi', 'st'), 0x5A2: ('concmpo', 'st'), 0x5A3: ('concmpi', 'st'),
    0x5A4: ('cmpinco', 'std'), 0x5A5: ('cmpinci', 'std'), 0x5A6: ('cmpdeco', 'std'), 0x5A7: ('cmpdeci', 'std'),
    0x5AC: ('scanbyte', 'st'), 0x5AE: ('chkbit', 'st'),
    0x5B0: ('addc', 'std'), 0x5B2: ('subc', 'std'),
    0x5CC: ('mov', 'sd'), 0x5DC: ('movl', 'sd'), 0x5EC: ('movt', 'sd'), 0x5FC: ('movq', 'sd'),
    0x600: ('synmov', 'st'), 0x601: ('synmovl', 'st'), 0x602: ('synmovq', 'st'), 0x615: ('synld', 'sd'),
    0x610: ('atmod', 'std'), 0x612: ('atadd', 'std'),
    0x640: ('spanbit', 'sd'), 0x641: ('scanbit', 'sd'), 0x642: ('daddc', 'std'), 0x643: ('dsubc', 'std'),
    0x644: ('dmovt', 'sd'), 0x645: ('modac', 'std'),
    0x650: ('modify', 'std'), 0x651: ('extract', 'std'), 0x654: ('modtc', 'std'), 0x655: ('modpc', 'std'),
    0x660: ('calls', 's'), 0x66B: ('mark', ''), 0x66C: ('fmark', ''), 0x66D: ('flushreg', ''),
    0x66F: ('syncf', ''), 0x670: ('emul', 'std'), 0x671: ('ediv', 'std'),
    0x674: ('cvtir', 'sdF'), 0x675: ('cvtilr', 'sdF'), 0x676: ('scalerl', 'stdF'), 0x677: ('scaler', 'stdF'),
    0x680: ('atanr', 'stdF'), 0x681: ('logepr', 'stdF'), 0x682: ('logr', 'stdF'), 0x683: ('remr', 'stdF'),
    0x684: ('cmpor', 'stF'), 0x685: ('cmpr', 'stF'), 0x688: ('sqrtr', 'sdF'), 0x689: ('expr', 'sdF'),
    0x68A: ('logbnr', 'sdF'), 0x68B: ('roundr', 'sdF'), 0x68C: ('sinr', 'sdF'), 0x68D: ('cosr', 'sdF'),
    0x68E: ('tanr', 'sdF'), 0x68F: ('classr', 'sF'),
    0x690: ('atanrl', 'stdF'), 0x691: ('logeprl', 'stdF'), 0x692: ('logrl', 'stdF'), 0x693: ('remrl', 'stdF'),
    0x694: ('cmporl', 'stF'), 0x695: ('cmprl', 'stF'), 0x698: ('sqrtrl', 'sdF'), 0x699: ('exprl', 'sdF'),
    0x69A: ('logbnrl', 'sdF'), 0x69B: ('roundrl', 'sdF'), 0x69C: ('sinrl', 'sdF'), 0x69D: ('cosrl', 'sdF'),
    0x69E: ('tanrl', 'sdF'), 0x69F: ('classrl', 'sF'),
    0x6C0: ('cvtri', 'sdF'), 0x6C1: ('cvtril', 'sdF'), 0x6C2: ('cvtzri', 'sdF'), 0x6C3: ('cvtzril', 'sdF'),
    0x6C9: ('movr', 'sdF'), 0x6D9: ('movrl', 'sdF'), 0x6E1: ('movre', 'sdF'), 0x6E2: ('cpysre', 'stdF'),
    0x6E3: ('cpyrsre', 'stdF'),
    0x701: ('mulo', 'std'), 0x708: ('remo', 'std'), 0x70B: ('divo', 'std'),
    0x741: ('muli', 'std'), 0x748: ('remi', 'std'), 0x749: ('modi', 'std'), 0x74B: ('divi', 'std'),
    0x78B: ('divr', 'stdF'), 0x78C: ('mulr', 'stdF'), 0x78D: ('subr', 'stdF'), 0x78F: ('addr', 'stdF'),
    0x79B: ('divrl', 'stdF'), 0x79C: ('mulrl', 'stdF'), 0x79D: ('subrl', 'stdF'), 0x79F: ('addrl', 'stdF'),
}
FLIT = {0: 'fp0', 1: 'fp1', 2: 'fp2', 3: 'fp3', 16: '0.0', 22: '1.0'}


def sx(v, bits):
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


def rd(img, base, a):
    return struct.unpack_from('<I', img, a - base)[0]


def decode(img, a, base=0):
    w = rd(img, base, a)
    op = w >> 24
    info = {'kind': 'seq', 'target': None, 'op': op}
    if op < 0x20:
        name = CTRL.get(op)
        if name is None:
            return 4, '.word 0x%08x' % w, {'kind': 'bad', 'target': None, 'op': op}
        disp = sx(w & 0xFFFFFC, 24)
        t = (a + disp) & 0xFFFFFFFF
        if name == 'ret':
            info['kind'] = 'ret'; return 4, 'ret', info
        if name.startswith('fault'):
            return 4, name, info
        info['target'] = t
        info['kind'] = {'b': 'jmp', 'call': 'call', 'bal': 'call'}.get(name, 'cjmp')
        return 4, '%s 0x%x' % (name, t), info
    if op < 0x40:
        name = COBR.get(op)
        if name is None:
            return 4, '.word 0x%08x' % w, {'kind': 'bad', 'target': None, 'op': op}
        s1 = (w >> 19) & 31; s2 = (w >> 14) & 31; m1 = (w >> 13) & 1
        if op < 0x28:
            return 4, '%s %s' % (name, REGN[s1]), info
        disp = sx(w & 0x1FFC, 13)
        t = (a + disp) & 0xFFFFFFFF
        src1 = str(s1) if m1 else REGN[s1]
        info['kind'] = 'cjmp'; info['target'] = t
        return 4, '%s %s,%s,0x%x' % (name, src1, REGN[s2], t), info
    if op >= 0x80:
        name = MEM.get(op)
        if name is None:
            return 4, '.word 0x%08x' % w, {'kind': 'bad', 'target': None, 'op': op}
        reg = REGN[(w >> 19) & 31]; abase = REGN[(w >> 14) & 31]
        length = 4; ea = None; absaddr = None
        if not (w >> 12) & 1:  # MEMA
            off = w & 0xFFF
            if (w >> 13) & 1:
                ea = '0x%x(%s)' % (off, abase)
            else:
                ea = '0x%x' % off; absaddr = off
        else:
            mode = (w >> 10) & 15; scale = 1 << ((w >> 7) & 7); idx = REGN[w & 31]
            if mode in (5, 12, 13, 14, 15):
                d = rd(img, base, a + 4); length = 8
            if mode == 4:
                ea = '(%s)' % abase
            elif mode == 5:
                absaddr = (a + 8 + d) & 0xFFFFFFFF; ea = '0x%x(ip)' % absaddr
            elif mode == 7:
                ea = '(%s)[%s*%d]' % (abase, idx, scale)
            elif mode == 12:
                ea = '0x%x' % d; absaddr = d
            elif mode == 13:
                ea = '0x%x(%s)' % (d, abase)
            elif mode == 14:
                ea = '0x%x[%s*%d]' % (d, idx, scale)
            elif mode == 15:
                ea = '0x%x(%s)[%s*%d]' % (d, abase, idx, scale)
            else:
                return 4, '.word 0x%08x' % w, {'kind': 'bad', 'target': None, 'op': op}
        info['ea_abs'] = absaddr
        if name in ('bx', 'balx', 'callx'):
            info['kind'] = {'bx': 'ijmp', 'balx': 'icall', 'callx': 'icall'}[name]
            if absaddr is not None:
                info['target'] = absaddr
                info['kind'] = {'bx': 'jmp', 'balx': 'call', 'callx': 'call'}[name]
            if name == 'balx':
                return length, '%s %s,%s' % (name, ea, reg), info
            return length, '%s %s' % (name, ea), info
        if name.startswith('st'):
            return length, '%s %s,%s' % (name, reg, ea), info
        return length, '%s %s,%s' % (name, ea, reg), info
    # REG
    opc = (op << 4) | ((w >> 7) & 15)
    ent = REG.get(opc)
    if ent is None:
        return 4, '.word 0x%08x' % w, {'kind': 'bad', 'target': None, 'op': op}
    name, pat = ent
    fl = 'F' in pat
    dst = (w >> 19) & 31; s2 = (w >> 14) & 31; m3 = (w >> 13) & 1; m2 = (w >> 12) & 1; m1 = (w >> 11) & 1
    s1 = w & 31

    def opnd(v, m):
        if m:
            return FLIT.get(v, '?lit%d' % v) if fl else str(v)
        return REGN[v]
    parts = []
    for ch in pat.replace('F', ''):
        if ch == 's': parts.append(opnd(s1, m1))
        elif ch == 't': parts.append(opnd(s2, m2))
        elif ch == 'd': parts.append(opnd(dst, m3))
    if name == 'calls':
        info['kind'] = 'syscall'
    return 4, '%s %s' % (name, ','.join(parts)), info


def main():
    args = sys.argv[1:]
    base = 0
    if '--base' in args:
        i = args.index('--base'); base = int(args[i + 1], 16); del args[i:i + 2]
    img = open(args[0], 'rb').read()
    a = int(args[1], 16); n = int(args[2]) if len(args) > 2 else 40
    for _ in range(n):
        ln, txt, _i = decode(img, a, base)
        raw = ' '.join('%08x' % rd(img, base, a + k) for k in range(0, ln, 4))
        print('%08x: %-18s %s' % (a, raw, txt))
        a += ln


if __name__ == '__main__':
    main()
