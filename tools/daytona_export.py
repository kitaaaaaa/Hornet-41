"""Export Daytona USA car and course models as glTF binary (.glb), from a frame the game wrote with M2_EXPORT.

usage:
  set M2_EXPORT=<frame> when running daytona.exe (or work/daytona_boot.exe): that frame's object list
  (work/export/objects.txt) and the memories it draws from (polygon ROM and RAM, texture ROM and RAM, luma,
  palette and colour tables) are written to work/export.
  python tools/daytona_export.py <export dir> <out.glb> --course   the course cells (routine 0x17A80's objects),
                                                                   in course coordinates
  python tools/daytona_export.py <export dir> <out.glb> --cars     each car the frame drew (car select: body,
                                                                   its parts and four wheels), in car coordinates

Model parsing, decal layering and the glTF writer are the Motor Raid port's tools/m2export.py (same Model 2
polygon format). Colours are this port's renderer (src/video/m2video.c): texel -> luma RAM -> palette ->
colour table, with the game's colour table black = 100 (not MAME's 64). Each surface is baked as the game shows
it facing the light straight on (brightness = diffuse + ambient of its texture parameter entry).
Coordinates: Model 2 (x right, y up, z forward) -> glTF (x right, y up, z backward). Units are the game's.
"""
import json
import os
import struct
import sys
import zlib

DECAL_LIFT = 0.0002          # layer lift, as a fraction of the model size (the hardware sorts instead of depth-testing)


def u32(b, a):
    return struct.unpack_from('<I', b, a)[0]


def f32(b, a):
    return struct.unpack_from('<f', b, a)[0]


class Rom:
    """The frame's memories (work/export) and object list."""
    def __init__(self, d):
        rd = lambda n: open(os.path.join(d, n), 'rb').read()
        self.poly, self.tex, self.geotex = rd('poly.bin'), rd('tex.bin'), rd('geotex.bin')
        self.pram = [rd('pram0.bin'), rd('pram1.bin')]
        self.tp = [(0.0, 0.0)] * 32
        self.objects = []   # (tpa, tha, oba, count, mode, writers, matrix)
        for line in open(os.path.join(d, 'objects.txt')):
            f = line.split()
            if f[0] == 'tp':
                self.tp[int(f[1])] = (float(f[2]), float(f[3]))
            elif f[0] == 'obj':
                oba, count, tpa, tha = int(f[1], 16), int(f[2]), int(f[3], 16), int(f[4], 16)
                mode = int(f[6], 16)
                writers = tuple(int(x, 16) for x in f[10:13])
                m = [float(x) for x in f[14:26]]
                self.objects.append((tpa, tha, oba, count, mode, writers, m))
        self.no_normals = False

    def model(self, i):
        tpa, tha, oba, count, mode, _, _ = self.objects[i]
        self.no_normals = (mode & 2) != 0   # src/video/m2geo.c parse_object: normals = (mode & 2) == 0
        return tpa, tha, oba, count

    def source(self, oba):
        """(words, byte offset) of an object, as src/video/m2geo.c reads it."""
        if oba & 0x01000000:
            return self.pram[1], (oba & 0x7FFF) * 4
        if oba & 0x00800000:
            return self.poly, (oba & 0x3FFFFF) * 4
        return self.pram[0], (oba & 0x7FFF) * 4

    def tex16(self, a):
        """Texture point / header word (src/video/m2geo.c tex16): bit 23 = the geometrizer's texture RAM."""
        if a & 0x800000:
            return struct.unpack_from('<H', self.geotex, (a & 0xFFFF) * 2)[0]
        return struct.unpack_from('<H', self.tex, (a & 0x7FFFFF) * 2)[0]

    def light(self, attr):
        """(diffuse, ambient) for a polygon, from the texture parameters the game sent (op 0x0b)."""
        return self.tp[(attr >> 18) & 31]


def sext5(v):
    v &= 0x1F
    return v - 32 if v & 0x10 else v


def sort_ranks(polys):
    """Per polygon, how near its sort depth is taken (attr bits 10-11): 2 = nearest point (mode 1),
    1 = farthest point (mode 2), 0 = farthest of all (mode 3); mode 0 takes the previous polygon's."""
    ranks, prev = [], 1
    for verts, uvs, th, attr, normal in polys:
        r = {1: 2, 2: 1, 3: 0}.get((attr >> 10) & 3, prev)
        ranks.append(r)
        prev = r
    return ranks


def model_planes(polys):
    """(unit normal, offset, corners, sort rank) of each polygon, for layering a model drawn later with the
    same matrix."""
    out = []
    for (verts, uvs, th, attr, n), r in zip(polys, sort_ranks(polys)):
        ln = (n[0] ** 2 + n[1] ** 2 + n[2] ** 2) ** 0.5 or 1.0
        u = (n[0] / ln, n[1] / ln, n[2] / ln)
        # quads need not be flat: the offset is the frontmost corner's (visible side = smaller offset), so a
        # layer placed in front of it is in front of the whole drawn surface
        out.append((u, min(u[0] * v[0] + u[1] * v[1] + u[2] * v[2] for v in verts), verts, r))
    return out


def _covers(u, base, pt):
    """pt (projected onto the base polygon's plane, normal u) lies inside the convex base polygon."""
    sgn = None
    for a, b in zip(base, base[1:] + base[:1]):
        e = [b[i] - a[i] for i in range(3)]; w = [pt[i] - a[i] for i in range(3)]
        s = (e[1] * w[2] - e[2] * w[1]) * u[0] + (e[2] * w[0] - e[0] * w[2]) * u[1] + (e[0] * w[1] - e[1] * w[0]) * u[2]
        if abs(s) < 1e-12:
            continue
        if sgn is None:
            sgn = s > 0
        elif (s > 0) != sgn:
            return False
    return True


def _base_under(verts, normal, under, tol):
    """The earlier polygon this one is drawn over: parallel (same facing), within tol of its plane, covering
    the centre. Returns ((unit normal, offset), its sort rank) or None."""
    ln = (normal[0] ** 2 + normal[1] ** 2 + normal[2] ** 2) ** 0.5 or 1.0
    n = (normal[0] / ln, normal[1] / ln, normal[2] / ln)
    c = [sum(v[i] for v in verts) / len(verts) for i in range(3)]
    best = None
    for u, d, base, r in under:
        if u[0] * n[0] + u[1] * n[1] + u[2] * n[2] < 0.999:
            continue
        dist = u[0] * c[0] + u[1] * c[1] + u[2] * c[2] - d
        if abs(dist) > tol or (best and abs(dist) >= abs(best[2])):
            continue
        if _covers(u, base, [c[i] - dist * u[i] for i in range(3)]):
            best = (u, d, dist, r)
    return ((best[0], best[1]), best[3]) if best else None


def parse_model(rom, idx, under=None, raw=False, addrs=None):
    """Drawn polygons of model idx: list of (verts, uvs (texels), th (4 u16), attr, stored normal).

    under: polygons (model_planes) of models drawn earlier with the same matrix. A polygon parallel to one of
    them, over it and within 0.5% of the model size of its plane is drawn over it by the hardware (the game sorts
    instead of depth-testing; the selection bikes' lettering sits up to 0.2% behind the body surface): it is
    put onto that plane and lifted one layer. raw: no lifting or snapping at all. addrs: (texture points,
    texture headers) to use instead of the model table's, e.g. those of the game's draw command."""
    tpa, tha, oba, count = rom.model(idx)
    if addrs:   # the texture point / header addresses of the game's actual draw command (op 0x01)
        tpa, tha = addrs
    if count == 0:   # MAME geo_object_data: a count of 0 rolls over to the maximum (Manx TT's riders use it)
        count = 0xFFFFF
    pb, a = rom.source(oba)

    def point(o):
        return (f32(pb, o), f32(pb, o + 4), f32(pb, o + 8))
    p0 = point(a); p1 = point(a + 12); a += 24
    polys = []
    level = 0   # z-sort mode 0 shares the previous polygon's sort depth and draws over it
    levels = []  # per drawn polygon: its z-sort mode 0 chain depth
    for _ in range(count):
        attr = u32(pb, a)
        if attr & 3 == 0:
            break
        normal = point(a + 4)   # facing and lighting come from this stored normal, not the vertex order
        p2 = point(a + 16)
        if rom.no_normals:   # objects drawn without stored normals: src/video/m2geo.c cross3(p0, p1, p2)
            e1 = [p1[k] - p0[k] for k in range(3)]; e2 = [p2[k] - p0[k] for k in range(3)]
            normal = (e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0])
        quad = attr & 1
        p3 = point(a + 28) if quad else p2
        a += 40
        verts = [p1, p0, p2] + ([p3] if quad else [])
        th = tuple(rom.tex16(tha + i) for i in range(4))
        uvs = []
        for i in range(len(verts)):
            v = rom.tex16(tpa + 2 * i)
            u = rom.tex16(tpa + 2 * i + 1)
            uvs.append((u / 8.0, v / 8.0))
        tpa += 2 * len(verts)
        tha += sext5(attr >> 12) * 4
        level = level + 1 if (attr >> 10) & 3 == 0 else 0
        # not drawn by the hardware: link bits 0 (geometrizer culls them) and renderer 1 (renderer discards)
        if (attr >> 8) & 3 and ((th[0] >> 13) & 3) != 1:
            polys.append((verts, uvs, th, attr, normal))
            levels.append(level)
        link = (attr >> 8) & 3
        if link in (0, 2):
            p0, p1 = p2, p3
        elif link == 1:
            p1 = p2
        else:
            p0 = p3
    if raw or not polys:
        return polys
    # Layers. The hardware sorts polygons instead of depth-testing, so a polygon parallel to an earlier one (of
    # this model, or of a model drawn before it with the same matrix), over it and within 0.5% of the model size
    # of its plane is drawn on top of it. Each such polygon goes onto the plane of the topmost one it lies on,
    # one layer above it; z-sort mode 0 chains also count as layers. A depth-buffered viewer then shows the same.
    xs = [v for p in polys for v in p[0]]
    diag = sum((max(v[i] for v in xs) - min(v[i] for v in xs)) ** 2 for i in range(3)) ** 0.5
    tol = 0.005 * diag
    under_tol = 0.0
    if under:
        cs = [q for _, _, base, _ in under for q in base]
        under_tol = 0.005 * sum((max(q[i] for q in cs) - min(q[i] for q in cs)) ** 2 for i in range(3)) ** 0.5
    # Which of two overlapping polygons the hardware draws on top follows their sort depth (src/video/m2geo.c
    # process_polygon zvalue, attr bits 10-11): mode 1 = nearest point, 2 = farthest point, 3 = farthest of all,
    # 0 = the previous polygon's depth (drawn after it). On a shared surface a nearer key is drawn later, so:
    # rank 3 < 2 < 1, mode 0 takes the previous polygon's rank; equal ranks keep the list order.
    ranks = sort_ranks(polys)
    info = []   # (unit normal, plane offset, centre, ln)
    for verts, uvs, th, attr, normal in polys:
        ln = (normal[0] ** 2 + normal[1] ** 2 + normal[2] ** 2) ** 0.5 or 1.0
        n = (normal[0] / ln, normal[1] / ln, normal[2] / ln)
        info.append((n, min(n[0] * v[0] + n[1] * v[1] + n[2] * v[2] for v in verts),   # frontmost corner
                     [sum(v[i] for v in verts) / len(verts) for i in range(3)], ln))

    def overlap(i, j):   # i lies over j or j over i, on the same surface
        ni, di, ci, _ = info[i]; nj, dj, cj, _ = info[j]
        if ni[0] * nj[0] + ni[1] * nj[1] + ni[2] * nj[2] < 0.999:
            return False
        dist = nj[0] * ci[0] + nj[1] * ci[1] + nj[2] * ci[2] - dj
        if abs(dist) > tol:
            return False
        return (_covers(nj, polys[j][0], [ci[k] - dist * nj[k] for k in range(3)]) or
                _covers(ni, polys[i][0], [cj[k] - (ni[0] * cj[0] + ni[1] * cj[1] + ni[2] * cj[2] - di) * ni[k] for k in range(3)]))
    # Each layered polygon is placed one step (unit) in front of the FINAL position of the polygon it is drawn
    # over (or one step behind it when it sorts under it), so the steps stack the way the hardware orders them.
    # Planes are (unit normal u, offset d) with the visible side towards -u: in front = smaller d.
    unit = DECAL_LIFT * max(diag, under_tol / 0.005 if under else 0.0)
    final = [None] * len(polys)   # (u, d) of each polygon's final plane, when it was moved
    for i in sorted(range(len(polys)), key=lambda i: (ranks[i], i)):   # bottom to top
        verts, uvs, th, attr, normal = polys[i]
        if under:
            b = _base_under(verts, normal, under, under_tol)
            if b:   # a model drawn earlier with the same matrix (its final, already layered planes)
                (u, d), br = b
                final[i] = (u, d - unit if ranks[i] >= br else d + unit)
        for j in range(len(polys)):
            if j == i or (ranks[j], j) > (ranks[i], i) or not overlap(i, j):
                continue
            u, d = final[j] if final[j] else (info[j][0], info[j][1])   # j is below i
            if final[i] is None or d - unit < final[i][1]:
                final[i] = (u, d - unit)
    out = []
    for i, (verts, uvs, th, attr, normal) in enumerate(polys):
        if final[i]:
            u, d0 = final[i]
            verts = [tuple(v[k] - (u[0] * v[0] + u[1] * v[1] + u[2] * v[2] - d0) * u[k] for k in range(3)) for v in verts]
        out.append((verts, uvs, th, attr, normal))
    return out


class State:
    def __init__(self, d):
        rd = lambda n: open(os.path.join(d, n), 'rb').read()
        self.t = [rd('texram0.bin'), rd('texram1.bin')]
        self.luma = rd('luma.bin')
        self.pal = rd('pal.bin')
        self.xlat = rd('xlat.bin')

    def texel(self, s, bx, by, x, y):
        x2, y2 = bx + x, by + y
        if x2 >= 1024:
            x2 -= 1024
            y2 ^= 1024
        off = (y2 // 2) * 512 + x2 // 2
        t = u32(self.t[s], ((off >> 1) & 0x7FFFF) * 4)
        if off & 1:
            t >>= 16
        if (y & 1) == 0:
            t >>= 8
        if (x & 1) == 0:
            t >>= 4
        return t & 15

    def xl(self, ch, col, luma):
        row = ch * 32 + ((col >> (ch * 5)) & 31)
        c = struct.unpack_from('<H', self.xlat, (row * 256 + luma) * 2)[0] & 0xFF
        # src/video/m2video.c: the game's colour table, 100 = black (prog writes 100 + colour/31 x luma/32 x 155)
        return max(0, min(255, int((c - 100.0) * 255.0 / 155.0 + 0.5)))

    def colour(self, th3, luma):
        col = struct.unpack_from('<H', self.pal, (0x1000 + ((th3 >> 6) & 0x3FF)) * 2)[0]
        return tuple(self.xl(ch, col, luma) for ch in range(3))

    def textured_luma(self, th1, step, bright):
        """step = blended texel value >> 1 (0..127); the renderer's luma for one texel."""
        lv = self.luma[(((th1 & 0xFF) << 7) + step) & 0x7FFF]
        return min((lv * bright // 256) & 0xFF, 0x3F)

    def texels(self, th):
        """(w, h, list of 4-bit texels) for texture header th, level 0."""
        th0, th1, th2, th3 = th
        w, h = 32 << (th0 & 7), 32 << ((th0 >> 3) & 7)
        tx, ty = 32 * (th2 & 0x3F), 32 * ((th2 >> 6) & 0x1F)
        s = 1 if th2 & 0x1000 else 0
        return w, h, [self.texel(s, tx, ty, x, y) for y in range(h) for x in range(w)]

    def texture(self, th, bright):
        """RGBA (w, h, bytes): texture th at brightness bright, as the renderer colours each texel."""
        w, h, tex = self.texels(th)
        transparent = (th[0] >> 13) & 1
        cols = {t: self.colour(th[3], self.textured_luma(th[1], (t << 4) >> 1, bright)) for t in set(tex)}
        out = bytearray(w * h * 4)
        for i, t in enumerate(tex):
            if transparent and t == 15:
                continue
            out[i * 4:i * 4 + 4] = bytes(cols[t] + (255,))
        return w, h, bytes(out)

    def value_texture(self, th):
        """RGBA (w, h, bytes): texel value * 16 in R (what the hardware blends), alpha 0 where transparent."""
        w, h, tex = self.texels(th)
        transparent = (th[0] >> 13) & 1
        out = bytearray(w * h * 4)
        for i, t in enumerate(tex):
            out[i * 4:i * 4 + 4] = bytes((t << 4, t << 4, t << 4, 0 if transparent and t == 15 else 255))
        return w, h, bytes(out)

    def lut(self, th):
        """RGBA (128, 256): colour for luma step x (blended value >> 1) at brightness y."""
        out = bytearray(128 * 256 * 4)
        cache = {}
        for y in range(256):
            for x in range(128):
                l = self.textured_luma(th[1], x, y)
                if l not in cache:
                    cache[l] = self.colour(th[3], l)
                o = (y * 128 + x) * 4
                out[o:o + 4] = bytes(cache[l] + (255,))
        return 128, 256, bytes(out)

    def flat_lut(self, th3):
        """RGBA (1, 256): untextured colour at brightness y."""
        return 1, 256, b''.join(bytes(self.colour(th3, y >> 2) + (255,)) for y in range(256))


def png(w, h, rgba):
    raw = b''.join(b'\x00' + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))
    def chunk(t, b): return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b) & 0xFFFFFFFF)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + \
        chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b'')


def facing_bright(rom, attr):
    """The game's brightness for a polygon facing the camera straight on (|normal . light| = 1)."""
    dif, amb = rom.light(attr)
    return int(max(0.0, min(255.0, dif + amb)))


def wrap_modes(th0):
    """(s, t) wrap: 'mirror' or 'repeat' (th0 bits 8/9 mirror). The hardware always repeats (the texel index is
    masked by the texture size, src/video/m2video.c fetch); the wrap bits 6/7 only stop bilinear filtering across
    the seam, so wrap 0 is not a clamp (Manx TT's road and walls repeat many times with wrap 0)."""
    m = lambda bw, bm: 'mirror' if (th0 >> bm) & 1 else 'repeat'
    return m(6, 8), m(7, 9)


def triangles(verts, normal):
    """Fan triangles (index triples) in glTF space, front side against the stored normal."""
    pos = [(x, y, -z) for x, y, z in verts]
    n = (normal[0], normal[1], -normal[2])
    tris = []
    for t in range(1, len(verts) - 1):
        a, b, c = pos[0], pos[t], pos[t + 1]
        e1 = (b[0] - a[0], b[1] - a[1], b[2] - a[2]); e2 = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
        gn = (e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0])
        # the geometrizer culls a polygon when normal . point < 0 (point = camera-space vertex): a polygon
        # faces the viewer when its stored normal points away from it, so the front is against it
        tris.append((0, t, t + 1) if gn[0] * n[0] + gn[1] * n[1] + gn[2] * n[2] <= 0 else (0, t + 1, t))
    return pos, tris


def export(rom, state, model_ids, out_path):
    """model_ids: model numbers, or (model, State, name) for a model drawn with another state (a course whose
    texture RAM the game changes by section)."""
    gl ={'asset': {'version': '2.0', 'generator': 'daytona_export.py'}, 'scene': 0, 'scenes': [{'nodes': []}],
          'nodes': [], 'meshes': [], 'materials': [], 'textures': [], 'images': [], 'samplers': [],
          'accessors': [], 'bufferViews': [], 'buffers': []}
    blob = bytearray()

    def view(data, target=None):
        while len(blob) % 4:
            blob.append(0)
        v = {'buffer': 0, 'byteOffset': len(blob), 'byteLength': len(data)}
        if target:
            v['target'] = target
        blob.extend(data)
        gl['bufferViews'].append(v)
        return len(gl['bufferViews']) - 1

    materials = {}
    samplers = {}
    gl_wrap = {'mirror': 33648, 'repeat': 10497, 'clamp': 33071}

    def material(th, attr, state):
        th0 = th[0]
        textured = (th0 >> 14) & 1
        bright = facing_bright(rom, attr)
        key = (th if textured else ('flat', th[3]), bright, (attr >> 17) & 1, (th0 >> 15) & 1, id(state))
        if key in materials:
            return materials[key]
        m = {'doubleSided': bool((attr >> 17) & 1), 'pbrMetallicRoughness': {'metallicFactor': 0.0, 'roughnessFactor': 1.0}}
        if textured:
            w, h, rgba = state.texture(th, bright)
            gl['images'].append({'bufferView': view(png(w, h, rgba)), 'mimeType': 'image/png'})
            sk = tuple(gl_wrap[x] for x in wrap_modes(th0))
            if sk not in samplers:
                gl['samplers'].append({'magFilter': 9728, 'minFilter': 9728, 'wrapS': sk[0], 'wrapT': sk[1]})
                samplers[sk] = len(gl['samplers']) - 1
            gl['textures'].append({'source': len(gl['images']) - 1, 'sampler': samplers[sk]})
            m['pbrMetallicRoughness']['baseColorTexture'] = {'index': len(gl['textures']) - 1}
            if (th0 >> 13) & 1:
                m['alphaMode'] = 'MASK'
                m['alphaCutoff'] = 0.25   # the renderer keeps a blended texel when its opaque weight >= 1/4
        else:
            r, g, b = state.colour(th[3], bright >> 2)
            m['pbrMetallicRoughness']['baseColorFactor'] = [r / 255, g / 255, b / 255, 1.0]
        if (th0 >> 15) & 1:   # checkerboard: the renderer skips every other pixel
            m['alphaMode'] = 'BLEND'
            m['pbrMetallicRoughness'].setdefault('baseColorFactor', [1, 1, 1, 1])[3] = 0.5
        gl['materials'].append(m)
        materials[key] = len(gl['materials']) - 1
        return materials[key]

    for item in model_ids:
        mid, mstate, name, xf, addrs = (item + (None, None))[:5] if isinstance(item, tuple) else (item, state, 'model_%04x' % item, None, None)
        polys = parse_model(rom, mid, addrs=addrs)
        if not polys:
            continue
        if xf:   # 12 floats, geometrizer layout (x' = m0 x + m3 y + m6 z + m9): place the model as the game drew it
            tp = lambda v: (xf[0] * v[0] + xf[3] * v[1] + xf[6] * v[2] + xf[9], xf[1] * v[0] + xf[4] * v[1] + xf[7] * v[2] + xf[10],
                            xf[2] * v[0] + xf[5] * v[1] + xf[8] * v[2] + xf[11])
            tn = lambda v: (xf[0] * v[0] + xf[3] * v[1] + xf[6] * v[2], xf[1] * v[0] + xf[4] * v[1] + xf[7] * v[2],
                            xf[2] * v[0] + xf[5] * v[1] + xf[8] * v[2])
            polys = [([tp(v) for v in vs], uv, th, attr, tn(n)) for vs, uv, th, attr, n in polys]
        groups = {}
        for verts, uvs, th, attr, normal in polys:
            mat = material(th, attr, mstate)
            w, h = 32 << (th[0] & 7), 32 << ((th[0] >> 3) & 7)
            g = groups.setdefault(mat, ([], [], []))
            base = len(g[0])
            pos, tris = triangles(verts, normal)
            for p, (u, v) in zip(pos, uvs):
                g[0].append(p)
                g[1].append((u / w, v / h))
            for tri in tris:
                g[2].extend(base + i for i in tri)
        prims = []
        for mat, (pos, uv, idx) in groups.items():
            pv = view(b''.join(struct.pack('<3f', *p) for p in pos), 34962)
            mn = [min(p[i] for p in pos) for i in range(3)]
            mx = [max(p[i] for p in pos) for i in range(3)]
            gl['accessors'].append({'bufferView': pv, 'componentType': 5126, 'count': len(pos), 'type': 'VEC3', 'min': mn, 'max': mx})
            pa = len(gl['accessors']) - 1
            tv = view(b''.join(struct.pack('<2f', *t) for t in uv), 34962)
            gl['accessors'].append({'bufferView': tv, 'componentType': 5126, 'count': len(uv), 'type': 'VEC2'})
            ta = len(gl['accessors']) - 1
            iv = view(struct.pack('<%dI' % len(idx), *idx), 34963)
            gl['accessors'].append({'bufferView': iv, 'componentType': 5125, 'count': len(idx), 'type': 'SCALAR'})
            prims.append({'attributes': {'POSITION': pa, 'TEXCOORD_0': ta}, 'indices': len(gl['accessors']) - 1, 'material': mat})
        gl['meshes'].append({'name': name, 'primitives': prims})
        gl['nodes'].append({'name': name, 'mesh': len(gl['meshes']) - 1})
        gl['scenes'][0]['nodes'].append(len(gl['nodes']) - 1)
    while len(blob) % 4:
        blob.append(0)
    gl['buffers'].append({'byteLength': len(blob)})
    for k in ('textures', 'images', 'samplers', 'materials'):
        if not gl[k]:
            del gl[k]
    js = json.dumps(gl, separators=(',', ':')).encode()
    js += b' ' * ((4 - len(js) % 4) % 4)
    with open(out_path, 'wb') as f:
        f.write(struct.pack('<III', 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(blob)))
        f.write(struct.pack('<II', len(js), 0x4E4F534A) + js)
        f.write(struct.pack('<II', len(blob), 0x004E4942) + blob)
    return len(gl['meshes']), len(materials)


def mat_inverse(m):
    """Inverse of a geometrizer matrix (x' = m0 x + m3 y + m6 z + m9, ...)."""
    a, b, c = m[0], m[3], m[6]
    d, e, f = m[1], m[4], m[7]
    g, h, i = m[2], m[5], m[8]
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    r = [(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det,
         (f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det,
         (d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det]   # rows of the 3x3 inverse
    t = m[9:12]
    tr = [-(r[3 * k] * t[0] + r[3 * k + 1] * t[1] + r[3 * k + 2] * t[2]) for k in range(3)]
    # back to geometrizer layout (column-major 3x3, then translation)
    return [r[0], r[3], r[6], r[1], r[4], r[7], r[2], r[5], r[8]] + tr


def mat_mul(p, q):
    """p after q, geometrizer layout."""
    P = lambda r, c: p[c * 3 + r]
    Q = lambda r, c: q[c * 3 + r]
    out = [sum(P(r, k) * Q(k, c) for k in range(3)) for c in range(3) for r in range(3)]
    out += [sum(P(r, k) * q[9 + k] for k in range(3)) + p[9 + r] for r in range(3)]
    return out


COURSE_WRITER = 0x17AAC   # routine 0x17A80 draws the course cells, all with the camera matrix (course space)
CAR_WRITER = 0x226978     # car select: a car's body; its other parts and wheels follow


def main():
    d, out = sys.argv[1:3]
    rom, state = Rom(d), State(d)
    items = []
    if '--course' in sys.argv:
        cam = None
        for i, o in enumerate(rom.objects):
            if o[5][0] == COURSE_WRITER:
                cam = cam or o[6]
                items.append((i, state, 'cell_%08x' % o[2], mat_mul(mat_inverse(cam), o[6]), None))
    elif '--cars' in sys.argv:
        car, base = -1, None
        for i, o in enumerate(rom.objects):
            w = o[5]
            if w[0] == CAR_WRITER:
                car, base, part = car + 1, mat_inverse(o[6]), 0
            elif base is None or not (w[0] in (0x226984, 0x226990) or w[1] == 0x226994):
                base = None if w[0] != CAR_WRITER else base
                continue
            apart = [1, 0, 0, 0, 1, 0, 0, 0, 1, 4.0 * car, 0, 0]   # cars side by side, 4 units apart
            items.append((i, state, 'car%d_part%d_%08x' % (car, part, o[2]), mat_mul(apart, mat_mul(base, o[6])), None))
            part += 1
    else:
        sys.exit(__doc__)
    meshes, mats = export(rom, state, items, out)
    print('%s: %d models, %d materials' % (out, meshes, mats))


if __name__ == '__main__':
    main()
