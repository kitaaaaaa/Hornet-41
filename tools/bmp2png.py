"""Convert a bottom-up 24-bit BMP (as written by motoraid.exe --shot) to PNG. Standard library only.

usage: python tools/bmp2png.py in.bmp out.png
"""
import struct, sys, zlib


def main():
    b = open(sys.argv[1], 'rb').read()
    off, = struct.unpack_from('<I', b, 10)
    w, h = struct.unpack_from('<ii', b, 18)
    stride = (w * 3 + 3) & ~3
    rows = []
    for y in range(h - 1, -1, -1):
        r = b[off + y * stride: off + y * stride + w * 3]
        px = bytearray(len(r))
        px[0::3], px[1::3], px[2::3] = r[2::3], r[1::3], r[0::3]   # BGR -> RGB
        rows.append(b'\x00' + bytes(px))
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + \
        chunk(b'IDAT', zlib.compress(b''.join(rows), 9)) + chunk(b'IEND', b'')
    open(sys.argv[2], 'wb').write(png)


if __name__ == '__main__':
    main()
