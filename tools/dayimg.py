"""Build Daytona USA (Rev A) i960 images from roms/: work/prog.bin (0x40000) and work/code.bin
(ROM at 0 and again at 0x200000)."""
import os, struct, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
def l32w(even, odd):
    e = open(os.path.join(ROOT, 'roms', even), 'rb').read(); o = open(os.path.join(ROOT, 'roms', odd), 'rb').read()
    out = bytearray(len(e) * 2)
    for i in range(0, len(e), 2):
        out[i * 2:i * 2 + 2] = e[i:i + 2]; out[i * 2 + 2:i * 2 + 4] = o[i:i + 2]
    return bytes(out)
prog = l32w('epr-16722a.12', 'epr-16723a.13')
if __name__ == '__main__':
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'work')
    img = bytearray(0x240000); img[:len(prog)] = prog; img[0x200000:0x240000] = prog   # boot copies ROM 0-0x1ffff to RAM 0x200000; 0x220000 = ROM 0x20000 (MAME)
    open(os.path.join(out, 'prog.bin'), 'wb').write(prog); open(os.path.join(out, 'code.bin'), 'wb').write(img)
    w = lambda a: struct.unpack_from('<I', prog, a)[0]
    print('IBR start %x prcb %x' % (w(0x10), w(0x14)))
    prcb = w(0x14); print('PRCB fault %x ctl %x int %x sys %x' % (w(prcb), w(prcb + 4), w(prcb + 0x10), w(prcb + 0x14)))
    it = w(prcb + 0x10); print('int vectors', sorted({'%x' % w(it + 4 * v + 4) for v in range(8, 256) if w(it + 4 * v + 4) & 0xfff00000 == 0}))
    ft = w(prcb); print('faults', sorted({'%x' % (w(ft + 8 * i) & ~3) for i in range(32)}))
    st = w(prcb + 0x14); print('sysproc', sorted({'%x' % (w(st + 0x30 + 4 * i) & ~3) for i in range(260) if w(st + 0x30 + 4 * i) & 0xfff00000 == 0 and w(st + 0x30 + 4 * i)}))
