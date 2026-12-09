"""Code discovery for the Motor Raid i960 image (ROM at 0, RAM copy of ROM 0xb0000 at 0x200000).

Finds functions and, per function, every instruction address, switch tables and resume points.
Sources: boot / IRQ / fault entries, direct calls, switch tables (ld TABLE[r*4]; bx), pointer tables
used by callx, `lda` constants that point at code, and an optional extra-entries file written by
the runtime when it meets an address it has no code for.

usage: python tools/i960discover.py <code.bin> [extra_entries.txt]   (prints a summary)
"""
import struct, sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from i960dis import decode

CODE_RANGES = ((0x400, 0x100000), (0x200000, 0x220000))
BOOT_ENTRIES = [0x5e0, 0x6a0, 0x710, 0x350, 0x390, 0x3c0, 0x400, 0x440, 0x480, 0x4c0, 0x500, 0x530, 0x560,
                0x36e30, 0x37030, 0x37070, 0x37130]


def is_code_addr(v):
    return v & 3 == 0 and any(lo <= v < hi for lo, hi in CODE_RANGES)


class Image:
    def __init__(self, data):
        self.data = data

    def word(self, a):
        return struct.unpack_from('<I', self.data, a)[0]

    def dec(self, a):
        return decode(self.data, a)


def fields(w):
    return {'op': w >> 24, 'dst': (w >> 19) & 31, 's2': (w >> 14) & 31, 's1': w & 31,
            'memb': (w >> 12) & 1, 'mode': (w >> 10) & 15, 'scale': (w >> 7) & 7}


def table_at(img, pc, reg, insns):
    """Look back from an indirect bx/callx at pc for `ld DISP[idx*4],reg`. Returns (table, count|None)."""
    back = [a for a in insns if a < pc][-4:]
    for a in reversed(back):
        w = img.word(a)
        f = fields(w)
        if f['op'] == 0x90 and f['memb'] and f['mode'] == 14 and f['scale'] == 2 and f['dst'] == reg:
            table = img.word(a + 4)
            idx = f['s1']
            count = None
            for b in reversed([x for x in insns if x < a][-4:]):
                g = fields(img.word(b))
                wb = img.word(b)
                if g['op'] in (0x34, 0x36) and (wb >> 13) & 1 and g['s2'] == idx:   # cmpobl/cmpoble lit,idx
                    count = ((wb >> 19) & 31) + 1
                    break
                if g['op'] == 0x58 and ((wb >> 7) & 15) == 1 and (wb >> 11) & 1 and g['dst'] == idx:  # and lit,x,idx
                    count = (wb & 31) + 1
                    break
            return table, count
    return None, None


def read_table(img, table, count, allow_zero):
    out = []
    n = count if count is not None else 256
    for i in range(n):
        a = table + 4 * i
        if not (0 <= a < len(img.data) - 3):
            break
        v = img.word(a)
        if v == 0 and allow_zero:
            continue
        if not is_code_addr(v):
            if count is None:
                break
            continue
        out.append(v)
    return out


def crawl_function(img, entry):
    """Returns dict: insns (sorted addr list), calls, ptrs (addresses from tables/lda), resumes, tables, bad."""
    seen = set()
    work = [entry]
    calls, ptrs, resumes, tables, bad = set(), set(), set(), {}, []
    order = []
    while work:
        a = work.pop()
        while a not in seen:
            if not is_code_addr(a):
                bad.append(a); break
            seen.add(a)
            order.append(a)
            ln, txt, info = img.dec(a)
            k = info['kind']
            if k == 'bad':
                if a in resumes:   # padding after a call that never returns (task switch): end of path
                    seen.discard(a); order.pop(); break
                bad.append(a); break
            w = img.word(a)
            op = w >> 24
            if ln == 8 and op == 0x8c:   # lda CONST: possible code pointer
                v = img.word(a + 4)
                if is_code_addr(v):   # any word-aligned code address: continuations loaded by lda (from the Gunblade port)
                    ptrs.add(v)
            if k == 'call':
                calls.add(info['target']); resumes.add(a + ln)
            elif k == 'icall' or k == 'syscall':
                resumes.add(a + ln)
                if op == 0x86:
                    reg = (w >> 14) & 31 if (w >> 12) & 1 and ((w >> 10) & 15) == 4 else None
                    if reg is not None:
                        t, n = table_at(img, a, reg, sorted(seen))
                        if t is not None:
                            ptrs.update(read_table(img, t, n, True))
            if k == 'jmp':
                work.append(info['target']); break
            if k == 'cjmp':
                work.append(info['target'])
            if k == 'ijmp':
                reg = (w >> 14) & 31 if (w >> 12) & 1 and ((w >> 10) & 15) == 4 else None
                if reg is not None:
                    t, n = table_at(img, a, reg, sorted(seen))
                    if t is not None:
                        tg = read_table(img, t, n, False)
                        tables[a] = (t, tg)
                        work.extend(tg)
                        resumes.update(tg)
                break
            if k == 'ret':
                break
            if op == 0x0b or op == 0x85:  # bal / balx: leaf call, returns to next insn
                resumes.add(a + ln)
            a += ln
    return {'insns': sorted(seen), 'calls': calls, 'ptrs': ptrs, 'resumes': resumes, 'tables': tables, 'bad': bad}


DATA_ALIGN = 16   # alignment a data word's target needs to count as a code pointer (Daytona: 4, set by i960recomp)


def data_pointers(img):
    """Words anywhere in program ROM that point at a likely function start: a 16-byte-aligned code
    address whose previous word is ret or zero padding (how the compiler lays out functions here)."""
    out = set()
    rom_end = 0x100000
    for a in range(0, rom_end - 3, 4):
        v = img.word(a)
        if v & (DATA_ALIGN - 1) or not is_code_addr(v) or v < 0x800:
            continue
        # functions can follow a data table directly (from the Gunblade port): a candidate that does not decode
        # as code is dropped by discover()
        out.add(v)
    return out


def discover(img, extra=()):
    funcs = {}
    todo = list(BOOT_ENTRIES) + list(extra) + sorted(data_pointers(img))
    while todo:
        e = todo.pop()
        if e in funcs or not is_code_addr(e):
            continue
        fn = crawl_function(img, e)
        if fn['bad']:
            # a pointer candidate that doesn't decode is not code: drop it unless it is a known entry
            if e not in BOOT_ENTRIES and e not in extra and e not in called:
                continue
        funcs[e] = fn
        for c in fn['calls'] | fn['ptrs']:
            if c not in funcs:
                todo.append(c)
                if c in fn['calls']:
                    called.add(c)
    return funcs


called = set()


def load_extra(path):
    if not path or not os.path.exists(path):
        return []
    out = []
    for line in open(path):
        line = line.split('#')[0].strip()
        if line:
            out.append(int(line, 16))
    return out


def main():
    img = Image(open(sys.argv[1], 'rb').read())
    extra = load_extra(sys.argv[2] if len(sys.argv) > 2 else None)
    funcs = discover(img, extra)
    allins = set()
    for f in funcs.values():
        allins.update(f['insns'])
    nbad = sum(1 for f in funcs.values() if f['bad'])
    print('%d functions, %d distinct instructions (~%d KB), %d functions with bad decodes, %d switch tables'
          % (len(funcs), len(allins), len(allins) * 4 // 1024, nbad, sum(len(f['tables']) for f in funcs.values())))
    import collections
    hist = collections.Counter()
    for a in allins:
        w = img.word(a)
        op = w >> 24
        key = '%02x' % op if op < 0x58 or op >= 0x80 else '%02x.%x' % (op, (w >> 7) & 15)
        hist[key] += 1
    print('opcodes used:', ' '.join('%s:%d' % kv for kv in sorted(hist.items())))
    for e, f in sorted(funcs.items()):
        if f['bad']:
            print('  bad decode in %x at %s' % (e, ' '.join('%x' % b for b in f['bad'][:4])))


if __name__ == '__main__':
    main()
