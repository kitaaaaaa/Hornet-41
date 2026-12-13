/* Model 2 video in OpenGL.
 * Tilemap: the System 24 layer per pixel on the GPU, adapted from the Operation Moongate port's
 * native Model 2 renderer (moon/src/moon_native.cpp) and rewired to the arcade's tile RAM layout;
 * behaviour follows MAME's segaic24 draw_common/draw_rect and model2 screen_update.
 * Polygons: projection, order and viewport as MAME's model2_v.cpp; texel fetch, bilinear filter,
 * mip levels, microtexture, translucency, luma and colour lookup as MAME's model2rd.ipp, except the deepest
 * mip level: MAME goes down to 2x2, but the game never stores a level past 5 (measured on a race frame's
 * texture RAM, every texture on screen: levels 0-5 are scaled copies of level 0, e.g. a 512x256 road to
 * 16x8; levels 6 and 7 are all zero), so a level past 5 reads texel 0 (a flat dark band on far road).
 * Everything is drawn at the native 496x384, then scaled to the window. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "glload.h"
#include "m2video.h"

static const char *kVs =
    "#version 430\n"
    "void main() { vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";

/* Tile RAM (u16 words): names 0x0000-0x3fff (4 layers x 64x64), line scroll 0x4000 (0x200 per
 * layer), scroll registers 0x5000 (h) / 0x5004 (v), window masks 0x6000 (layers 0,1) and 0x6800
 * (layers 2,3), 4 words per line, one bit per 8 pixels. */
static const char *kTileFs =
    "#version 430\n"
    "out vec4 oColor;\n"
    "layout(std430, binding = 4) readonly buffer Tiles { uint tw[]; };\n"
    "uniform usampler2D uSheet, uPal, uXlat;\n"
    "uniform int uHigh, uGamma, uRes, uEx;\n"
    "uniform int uPanoRows, uPanoStart;   /* Daytona sky panorama in tw[] from u16 0x8000 (rows x 256), 0 rows = none */\n"
    "const uint NONE = 0xffffffffu;\n"
    "uint rd16(int i) { uint w = tw[i >> 1]; return (i & 1) != 0 ? (w >> 16u) : (w & 0xffffu); }\n"
    "uint namePixel(uint name, int sx, int sy, uint tpri, bool opaque)\n"
    "{\n"
    "    uint c = name & 0x3fffu;\n"
    "    uint pen = texelFetch(uSheet, ivec2(int(c >> 7u) * 8 + (sx & 7), int(c & 127u) * 8 + (sy & 7)), 0).r;\n"
    "    if (!opaque && (pen == 0u || (name >> 15u) != tpri)) return NONE;\n"
    "    return ((name >> 7u) & 0xffu) * 16u + pen;\n"
    "}\n"
    "uint tilePixel(int L, int sx, int sy, uint tpri, bool opaque)\n"
    "{\n"
    "    uint name = rd16(L * 0x1000 + ((sy >> 3) & 63) * 64 + ((sx >> 3) & 63));\n"
    "    uint c = name & 0x3fffu;\n"
    "    uint pen = texelFetch(uSheet, ivec2(int(c >> 7u) * 8 + (sx & 7), int(c & 127u) * 8 + (sy & 7)), 0).r;\n"
    "    if (!opaque && (pen == 0u || (name >> 15u) != tpri)) return NONE;\n"
    "    return ((name >> 7u) & 0xffu) * 16u + pen;\n"
    "}\n"
    "uint layerPixel(int L, int x, int y, uint tpri, bool opaque)\n"
    "{\n"
    "    uint hscr = rd16(0x5000 + L), vscr = rd16(0x5004 + L), ctrl = rd16(0x5004 + (L & 2));\n"
    "    if ((vscr & 0x8000u) != 0u) return NONE;\n"
    "    if ((ctrl & 0x6000u) != 0u) {\n"
    "        if ((L & 1) != 0) return NONE;\n"
    "        uint mode = (ctrl & 0x6000u) >> 13u;\n"
    "        int vs = int(vscr & 0x1ffu);\n"
    "        uint hv = ((hscr & 0x8000u) != 0u) ? rd16(0x4000 + 0x200 * L + y) : hscr;\n"
    "        int h = int(hv & 0x1ffu);\n"
    "        int l = L;\n"
    "        if (mode == 1u) {\n"
    "            uint nv = (0u - vscr) & 0x1ffu;\n"
    "            if (((0u - vscr) & 0x200u) == 0u) l ^= 1;\n"
    "            if (uint(y) >= nv) l ^= 1;\n"
    "            int row = ((y + vs) & 511) >> 3;\n"
    "            if (l == 2 && (x < 0 || x >= 496) && row >= 6 && row < 6 + uPanoRows) {\n"
    "                /* widescreen: the sky panorama's own next columns (the tilemap holds 64 of its 256) */\n"
    "                int cc = (248 - h) >> 3, pc = uPanoStart + ((cc - uPanoStart) & 63);\n"
    "                int col = (pc + (((x - h) >> 3) - cc)) & 255;\n"
    "                return namePixel(rd16(0x8000 + (row - 6) * 256 + col), (x - h) & 7, (y + vs) & 511, tpri, opaque);\n"
    "            }\n"
    "            return tilePixel(l, (x - h) & 511, (y + vs) & 511, tpri, opaque);\n"
    "        }\n"
    "        /* the two layers side by side make one 1024-wide strip; widescreen reads on past the edges */\n"
    "        if ((hv & 0x200u) == 0u) l ^= 1;\n"
    "        int q = (x - h) & 1023;\n"
    "        if (q < 512) l ^= 1;\n"
    "        return tilePixel(l, q & 511, (y + vs) & 511, tpri, opaque);\n"
    "    }\n"
    "    int sx;\n"
    "    if ((hscr & 0x8000u) != 0u) sx = int((0u - rd16(0x4000 + 0x200 * L + y)) & 0x1ffu);\n"
    "    else sx = int((0u - hscr) & 0x1ffu);\n"
    "    int sy = int(vscr & 0x1ffu) + y;\n"
    "    /* a single 512-wide layer has nothing beyond the 496 shown (its last 16 columns are never on\n"
    "       screen and may hold anything), so widescreen leaves it out past the edges */\n"
    "    if (x < 0 || x >= 496) return NONE;\n"
    "    uint m = rd16((L >= 2 ? 0x6800 : 0x6000) + y * 4 + (x >> 7));\n"
    "    if ((L & 1) != 0) m = ~m & 0xffffu;\n"
    "    if ((m & (0x8000u >> uint((x & 127) >> 3))) != 0u) return NONE;\n"
    "    return tilePixel(L, (x + sx) & 511, sy & 511, tpri, opaque);\n"
    "}\n"
    "uint xl(int ch, uint c) { return texelFetch(uXlat, ivec2(0x40, ch * 32 + int((c >> uint(ch * 5)) & 31u)), 0).r & 0xffu; }\n"
    "void main()\n"
    "{\n"
    "    ivec2 p = ivec2(int(gl_FragCoord.x) / uRes - uEx, 383 - int(gl_FragCoord.y) / uRes);\n"
    "    uint v = 0u;\n"
    "    if (uHigh != 0 && (p.x < 0 || p.x >= 496)) {\n"
    "        discard;\n"
    "    } else if (uHigh == 0) {\n"
    "        bool hit = false;\n"
    "        for (int L = 3; L >= 2; --L) { uint r = layerPixel(L, p.x, p.y, 0u, true); if (r != NONE) { v = r; hit = true; } }\n"
    "        for (int L = 1; L >= 0; --L) { uint r = layerPixel(L, p.x, p.y, 0u, false); if (r != NONE) { v = r; hit = true; } }\n"
    "        /* widescreen sides where no layer carries on (2D art ends at the 4:3 edge): black */\n"
    "        if (!hit && (p.x < 0 || p.x >= 496)) { oColor = vec4(0.0, 0.0, 0.0, 1.0); return; }\n"
    "    } else {\n"
    "        for (int L = 3; L >= 0; --L) { uint r = layerPixel(L, p.x, p.y, 1u, false); if (r != NONE) v = r; }\n"
    "        if (v == 0u) discard;\n"
    "    }\n"
    "    uint pal = texelFetch(uPal, ivec2(int(v), 0), 0).r;\n"
    "    vec3 c = vec3(xl(0, pal), xl(1, pal), xl(2, pal));\n"
    "    if (uGamma != 0) c = floor(max((c - 100.0) * 255.0 / 155.0 + 0.5, 0.0));   /* the game colour table: 100 = black (prog writes 100 + colour/31 x luma/32 x 155) */\n"
    "    oColor = vec4(c / 255.0, 1.0);\n"
    "}\n";

/* Polygon info, 3 ivec4 per polygon: {th0|th1<<16, th2|th3<<16, luma, texlod},
 * {center x, center y, 0, 0}, {viewport min x, max x, min y, max y} in screen pixels. */
static const char *kPolyVs =
    "#version 430\n"
    "layout(location = 0) in vec3 aPos;\n"
    "layout(location = 1) in vec2 aUv;\n"
    "layout(location = 2) in float aPoly;\n"
    "layout(location = 3) in float aLum;\n"
    "uniform vec2 uCrtc, uWide;   /* frame width, extra width each side (native pixels) */\n"
    "layout(std430, binding = 5) readonly buffer Polys { ivec4 P[]; };\n"
    "out vec2 vUv;\n"
    "out float vLum;\n"
    "flat out int vPoly;\n"
    "void main()\n"
    "{\n"
    "    int i = int(aPoly);\n"
    "    ivec4 c = P[i * 3 + 1];\n"
    "    float z = aPos.z + 1.17549435e-38;\n"
    "    float sx = uCrtc.x + float(c.x) + aPos.x / z;\n"
    "    float sy = (384.0 - float(c.y)) + uCrtc.y - aPos.y / z;\n"
    "    gl_Position = vec4(((sx + uWide.y) / uWide.x * 2.0 - 1.0) * aPos.z, (1.0 - sy / 384.0 * 2.0) * aPos.z, 0.0, aPos.z);\n"
    "    vUv = aUv;\n"
    "    vPoly = i;\n"
    "    vLum = aLum;\n"
    "}\n";

static const char *kPolyFs =
    "#version 430\n"
    "in vec2 vUv;\n"
    "in float vLum;   /* SMOOTH SHADING: brightness interpolated between corners (< 0 = flat) */\n"
    "flat in int vPoly;\n"
    "layout(location = 0) out vec4 oColor;\n"
    "layout(location = 1) out vec4 oInfo;   /* per pixel, the polygon shown: draw rank + 1, depth, layer, window + 1 */\n"
    "uniform int uPass;   /* 0 everything but wheels and car shadows, 1 the car shadows, 2 the wheels */\n"
    "uniform sampler2D uInfo;   /* passes 1 and 2: a copy of oInfo so far */\n"
    "layout(std430, binding = 5) readonly buffer Polys { ivec4 P[]; };\n"
    "layout(std430, binding = 6) readonly buffer Tex0 { uint T0[]; };\n"
    "layout(std430, binding = 7) readonly buffer Tex1 { uint T1[]; };\n"
    "layout(std430, binding = 8) readonly buffer Luma { uint LU[]; };\n"
    "layout(std430, binding = 9) readonly buffer Tex2 { uint T2[]; };   /* bank 1 (Manx TT models): its sheets, luma */\n"
    "layout(std430, binding = 10) readonly buffer Tex3 { uint T3[]; };\n"
    "layout(std430, binding = 11) readonly buffer Luma1 { uint LU1[]; };\n"
    "uniform usampler2D uPal, uXlat;   /* row 0 / rows 0-95: Motor Raid; row 1 / rows 96-191: bank 1 */\n"
    "uniform int uGamma, uRes, uEx;\n"
    "uniform int uDither, uFilter;   /* dither 0 off (blend), 1 native pixels, 2 output pixels; filter 0 nearest */\n"
    "uniform int uAniso;   /* anisotropic samples, 1 = off (the hardware's single sample) .. 16 */\n"
    "uniform int uLog2[128];\n"
    "int texw, texh, texx, texy, wrapx, wrapy, mirx, miry, sheet0, utexminlod, utexx, utexy, bank;\n"
    "uint sheetWord(int s, uint i) { return bank != 0 ? (s == 0 ? T2[i] : T3[i]) : (s == 0 ? T0[i] : T1[i]); }\n"
    "uint texel(uint bx, uint by, uint x, uint y, int s)\n"
    "{\n"
    "    uint x2 = bx + x, y2 = by + y;\n"
    "    if (x2 >= 1024u) { x2 -= 1024u; y2 ^= 1024u; }\n"
    "    uint off = (y2 / 2u) * 512u + x2 / 2u;\n"
    "    uint t = sheetWord(s, (off >> 1) & 0x7ffffu);\n"
    "    if ((off & 1u) != 0u) t >>= 16;\n"
    "    if ((y & 1u) == 0u) t >>= 8;\n"
    "    if ((x & 1u) == 0u) t >>= 4;\n"
    "    return t & 15u;\n"
    "}\n"
    "uint LERP(uint x, uint y, uint a) { return (x + (((y - x) * a) >> 8)) & 0x00ff00ffu; }\n"
    "uint fetch(bool tr, int level, int u, int v)\n"
    "{\n"
    "    uint tw, th, tx, ty; int s;\n"
    "    if (level == -1) { tw = 128u; th = 128u; tx = uint(utexx); ty = uint(utexy); s = sheet0 ^ 1;\n"
    "        u <<= (1 << utexminlod); v <<= (1 << utexminlod); }\n"
    "    else { tw = uint(texw) >> level; th = uint(texh) >> level;\n"
    "        tx = ((uint(texx) - 2048u) >> level) & 2047u; ty = ((uint(texy) - 1024u) >> level) & 1023u;\n"
    "        s = ((level & 1) == 0) ? sheet0 : (sheet0 ^ 1); u >>= level; v >>= level; }\n"
    "    if (mirx != 0 && (uint(u) & (tw << 8)) != 0u) u = ~u;\n"
    "    if (miry != 0 && (uint(v) & (th << 8)) != 0u) v = ~v;\n"
    "    u -= 0x80; v -= 0x80;\n"
    "    uint uf = uint(u) & 0xffu, vf = uint(v) & 0xffu;\n"
    "    if (uFilter == 0) { uf = uf >= 0x80u ? 0x100u : 0u; vf = vf >= 0x80u ? 0x100u : 0u; }\n"
    "    uint u0 = uint(u >> 8) & (tw - 1u), u1 = (u0 + 1u) & (tw - 1u);\n"
    "    uint v0 = uint(v >> 8) & (th - 1u), v1 = (v0 + 1u) & (th - 1u);\n"
    "    if (wrapx == 0 && u1 == 0u) { if (uf >= 0x80u) { u0 = u1; u1++; uf = 0u; } else { u1 = u0; u0--; uf = 0x100u; } }\n"
    "    if (wrapy == 0 && v1 == 0u) { if (vf >= 0x80u) { v0 = 0u; v1++; vf = 0u; } else { v1 = v0; v0--; vf = 0x100u; } }\n"
    "    uint t00 = texel(tx, ty, u0, v0, s) << 4, t01 = texel(tx, ty, u1, v0, s) << 4;\n"
    "    uint t10 = texel(tx, ty, u0, v1, s) << 4, t11 = texel(tx, ty, u1, v1, s) << 4;\n"
    "    if (tr) {\n"
    "        if (t00 != 0xf0u) t00 |= 0x00800000u; if (t01 != 0xf0u) t01 |= 0x00800000u;\n"
    "        if (t10 != 0xf0u) t10 |= 0x00800000u; if (t11 != 0xf0u) t11 |= 0x00800000u;\n"
    "        if (t00 == 0xf0u) t00 = t01 & 0xffu; if (t01 == 0xf0u) t01 = t00 & 0xffu;\n"
    "        if (t10 == 0xf0u) t10 = t11 & 0xffu; if (t11 == 0xf0u) t11 = t10 & 0xffu;\n"
    "    }\n"
    "    uint t0x = LERP(t00, t01, uf), t1x = LERP(t10, t11, uf);\n"
    "    if (tr) { if (t0x == 0xf0u) t0x = t1x & 0xffu; if (t1x == 0xf0u) t1x = t0x & 0xffu; }\n"
    "    return LERP(t0x, t1x, vf);\n"
    "}\n"
    "uint mipFetch(bool tr, bool utex, int mml, int maxLevel, int u, int v)   /* the hardware's sample: level by depth, blended to the next */\n"
    "{\n"
    "    int level = clamp(mml >> 7, 0, maxLevel);\n"
    "    uint t = fetch(tr, level, u, v);\n"
    "    if (mml > 0 && level < maxLevel) t = LERP(t, fetch(tr, level + 1, u, v), uint((mml & 127) << 1));\n"
    "    else if (utex && mml < 0) t = LERP(t, fetch(tr, -1, u, v), uint(min((-mml) >> utexminlod, 127)));\n"
    "    return t;\n"
    "}\n"
    "int fastLog2(float v)\n"
    "{\n"
    "    if (v < 0.0) return 0;\n"
    "    uint iv = floatBitsToUint(v) >> 16;\n"
    "    int e = int(iv >> 7) - 127;\n"
    "    return (e << 8) | uLog2[iv & 127u];\n"
    "}\n"
    "uint xl(int ch, uint c, uint luma) { return texelFetch(uXlat, ivec2(int(luma), bank * 96 + ch * 32 + int((c >> uint(ch * 5)) & 31u)), 0).r & 0xffu; }\n"
    "void main()\n"
    "{\n"
    "    vec2 uvx = dFdx(vUv), uvy = dFdy(vUv);   /* texel footprint of this pixel, for anisotropy */\n"
    "    ivec4 h = P[vPoly * 3], vp = P[vPoly * 3 + 2];\n"
    "    bank = P[vPoly * 3 + 1].z;\n"
    "    ivec2 px = ivec2(int(gl_FragCoord.x) / uRes - uEx, 383 - int(gl_FragCoord.y) / uRes);\n"
    "    if (px.x < vp.x || px.x > vp.y || px.y < vp.z || px.y > vp.w) discard;\n"
    "    int layer = P[vPoly * 3 + 1].w & 15, win = P[vPoly * 3 + 1].w >> 4;\n"
    "    float pz = 1.0 / gl_FragCoord.w;\n"
    "    if (uPass == 1) {   /* a car shadow shows over what was drawn before it in the game's order, and over ground\n"
    "                         * drawn after it unless that ground is well in front (the shadow is flat: on banked\n"
    "                         * road, and under the course's decals and skid marks, the game's order puts it below) */\n"
    "        vec4 s = texelFetch(uInfo, ivec2(gl_FragCoord.xy), 0);\n"
    "        if (s.x - 1.0 > float(vPoly) && !(s.w == float(win + 1) && s.z == 1.0 && s.y > pz * 0.85)) discard;\n"
    "    }\n"
    "    if (uPass == 2) {   /* a wheel against a car body: the nearer shows; against anything else, the game's order */\n"
    "        vec4 s = texelFetch(uInfo, ivec2(gl_FragCoord.xy), 0);\n"
    "        if (s.w == float(win + 1) && s.z == 3.0) { if (pz > s.y) discard; }\n"
    "        else if (s.x - 1.0 > float(vPoly)) discard;\n"
    "    }\n"
    "    uint th0 = uint(h.x) & 0xffffu, th1 = uint(h.x) >> 16, th2 = uint(h.y) & 0xffffu, th3 = uint(h.y) >> 16;\n"
    "    uint renderer = (th0 >> 13) & 3u;\n"
    "    bool checker = ((th0 >> 15) & 1u) != 0u;   /* the hardware translucency: every other pixel */\n"
    "    if (checker && uDither == 1 && ((px.x ^ px.y) & 1) == 0) discard;\n"
    "    if (checker && uDither == 2 && ((int(gl_FragCoord.x) ^ int(gl_FragCoord.y)) & 1) == 0) discard;\n"
    "    uint colorbase = (th3 >> 6) & 0x3ffu;\n"
    "    uint objluma = vLum >= 0.0 ? uint(clamp(vLum + 0.5, 0.0, 255.0)) : (uint(h.z) & 0xffu);\n"
    "    uint col = texelFetch(uPal, ivec2(int(colorbase) + 0x1000, bank), 0).r;\n"
    "    uint luma;\n"
    "    if ((renderer & 2u) == 0u) {\n"
    "        if (renderer == 1u) discard;\n"
    "        luma = objluma >> 2;\n"
    "    } else {\n"
    "        bool tr = (renderer & 1u) != 0u;\n"
    "        mirx = int((th0 >> 8) & 1u); miry = int((th0 >> 9) & 1u);\n"
    "        wrapx = int((th0 >> 6) & 1u) & (mirx ^ 1); wrapy = int((th0 >> 7) & 1u) & (miry ^ 1);\n"
    "        sheet0 = ((th2 & 0x1000u) != 0u) ? 1 : 0;\n"
    "        texw = 32 << int(th0 & 7u); texh = 32 << int((th0 >> 3) & 7u);\n"
    "        texx = 32 * int(th2 & 0x3fu); texy = 32 * int((th2 >> 6) & 0x1fu);\n"
    "        bool utex = ((th0 >> 12) & 1u) != 0u;\n"
    "        utexminlod = int((th0 >> 10) & 3u);\n"
    "        utexx = int((th2 >> 13) & 1u) * 128; utexy = int((th2 >> 14) & 3u) * 128;\n"
    "        int maxLevel = min(findMSB(min(texw, texh)) - 1, 5);   /* the game stores mips to level 5 at most (below) */\n"
    "        float z = 1.0 / gl_FragCoord.w;\n"
    "        int mml = -h.w + fastLog2(z);\n"
    "        int u = int(vUv.x * 256.0), v = int(vUv.y * 256.0);\n"
    "        uint t;\n"
    "        float lx = length(uvx), ly = length(uvy), lmaj = max(lx, ly), lmin = min(lx, ly);\n"
    "        int n = uAniso > 1 && lmin > 0.0 ? clamp(int(ceil(lmaj / lmin)), 1, uAniso) : 1;\n"
    "        if (n <= 1) t = mipFetch(tr, utex, mml, maxLevel, u, v);\n"
    "        else {   /* n samples along the footprint's long axis, each at the level of 1/n of it */\n"
    "            int amml = mml - int(128.0 * log2(float(n)) + 0.5);\n"
    "            vec2 ax = (lx >= ly ? uvx : uvy) * 256.0;\n"
    "            uint lo = 0u, hi = 0u;\n"
    "            for (int i = 0; i < n; i++) {\n"
    "                vec2 o = ax * ((float(i) + 0.5) / float(n) - 0.5);\n"
    "                uint sm = mipFetch(tr, utex, amml, maxLevel, u + int(o.x), v + int(o.y));\n"
    "                lo += sm & 0xffu; hi += (sm >> 16) & 0xffu;\n"
    "            }\n"
    "            t = (lo / uint(n)) | ((hi / uint(n)) << 16);\n"
    "        }\n"
    "        if (tr) { if (t < 0x00400000u) discard; t &= 0xffu; }\n"
    "        uint lb = ((th1 & 0xffu) << 7) + (t >> 1);\n"
    "        uint lv = ((bank != 0 ? LU1[(lb >> 2) & 0x1fffu] : LU[(lb >> 2) & 0x1fffu]) >> ((lb & 3u) * 8u)) & 0xffu;\n"
    "        luma = min((lv * objluma / 256u) & 0xffu, 0x3fu);\n"
    "        col &= 0x7fffu;\n"
    "    }\n"
    "    vec3 c = vec3(xl(0, col, luma), xl(1, col, luma), xl(2, col, luma));\n"
    "    if (uGamma != 0) c = floor(max((c - 100.0) * 255.0 / 155.0 + 0.5, 0.0));   /* the game colour table: 100 = black (prog writes 100 + colour/31 x luma/32 x 155) */\n"
    "    oColor = vec4(c / 255.0, checker && uDither == 0 ? 0.5 : 1.0);\n"
    "    oInfo = vec4(float(vPoly) + 1.0, pz, float(layer), float(win + 1));\n"
    "}\n";

/* HUD: the high-priority tiles, drawn at 496x384 into their own layer, then placed on the frame.
 * Widescreen moves each HUD element as a whole: uCls holds one class per 8x8 cell of that layer
 * (1 = pinned to the left edge, 2 = centred, 3 = pinned to the right edge), so a frame pixel shows
 * the layer pixel that lands on it under its own element's shift. */
static const char *kHudFs =
    "#version 430\n"
    "out vec4 oColor;\n"
    "uniform sampler2D uHud;\n"
    "uniform usampler2D uCls;\n"
    "uniform int uRes, uEx;\n"
    "uniform vec2 uClP, uClS, uClR;   /* dial cluster (class 4): pivot, shift (layer pixels, y up), cos and sin of its turn over its size */\n"
    "bool take(int sx, int y, uint k)\n"
    "{\n"
    "    if (sx < 0 || sx >= 496 || y < 0 || y >= 384) return false;\n"
    "    vec4 c = texelFetch(uHud, ivec2(sx, y), 0);\n"
    "    if (c.a == 0.0 || texelFetch(uCls, ivec2(sx >> 3, y >> 3), 0).r != k) return false;\n"
    "    oColor = c;\n"
    "    return true;\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    int x = int(gl_FragCoord.x) / uRes, y = int(gl_FragCoord.y) / uRes;\n"
    "    vec2 d = vec2(float(x - uEx), float(y)) - uClP - uClS;\n"
    "    vec2 q = uClP + vec2(uClR.x * d.x + uClR.y * d.y, -uClR.y * d.x + uClR.x * d.y);\n"
    "    if (take(int(floor(q.x)), int(floor(q.y)), 4u)) return;\n"
    "    if (take(x - uEx, y, 2u) || take(x, y, 1u) || take(x - 2 * uEx, y, 3u)) return;\n"
    "    discard;\n"
    "}\n";

static const int kLog2Table[128] = {
      0,   2,   5,   8,  11,  14,  16,  19,  22,  25,  27,  30,  33,  35,  38,  40,
     43,  46,  48,  51,  53,  56,  58,  61,  63,  65,  68,  70,  73,  75,  77,  80,
     82,  84,  87,  89,  91,  93,  96,  98, 100, 102, 104, 106, 109, 111, 113, 115,
    117, 119, 121, 123, 125, 127, 129, 132, 134, 136, 138, 140, 141, 143, 145, 147,
    149, 151, 153, 155, 157, 159, 161, 162, 164, 166, 168, 170, 172, 173, 175, 177,
    179, 181, 182, 184, 186, 188, 189, 191, 193, 194, 196, 198, 200, 201, 203, 205,
    206, 208, 209, 211, 213, 214, 216, 218, 219, 221, 222, 224, 225, 227, 229, 230,
    232, 233, 235, 236, 238, 239, 241, 242, 244, 245, 247, 248, 250, 251, 253, 254 };

static struct {
    GLuint prog, vao, tiles, sheet, pal, xlat;
    GLint uSheet, uPal, uXlat, uHigh, uGamma, uPanoRows, uPanoStart;
    GLuint polyProg, polyVao, polyVbo, polyInfo, tex0, tex1, luma, tex2, tex3, luma1, fbo, fboTex;
    GLuint infoTex, infoCopy;   /* shadow pass (port extension): what each pixel shows, and its copy for reading */
    GLint pPass, pInfo;
    int nv_main, nv_wheel;   /* polyVbo: everything else, then the wheels from nv_main, the car shadows from nv_wheel */
    GLint pPal, pXlat, pGamma, pLog2, pCrtc, pWide, pRes, pEx, pDither, pFilter, pAniso, uRes, uEx;
    int dither, filter, aniso, options_set;   /* graphics options (m2video_options) */
    GLuint hudProg, hudFbo, hudTex, clsTex;
    GLint hHud, hCls, hRes, hEx, hClP, hClS, hClR;
    int wide_w, ex, res_set, res, fb_w, fb_h; float aspect;   /* frame width (native pixels), extra each side, internal scale */
    uint8_t cls[48][62];   /* side per 8x8 cell of the HUD layer (rows bottom-up) */
    float *verts; size_t vcap;
    int32_t *info; size_t icap;
    int *order; size_t ocap;
    uint8_t *lin;            /* 1024 x 1024 pens, tile c at ((c >> 7) * 8, (c & 127) * 8) */
    uint8_t *last_char;      /* char RAM as last decoded */
    int gamma;
} V;

static GLuint compile(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "video: shader error: %s\n", log);
        return 0;
    }
    return s;
}

static GLuint link(const char *vsrc, const char *fsrc)
{
    GLuint vs = compile(GL_VERTEX_SHADER, vsrc), fs = compile(GL_FRAGMENT_SHADER, fsrc);
    if (!vs || !fs) return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        fprintf(stderr, "video: link error: %s\n", log);
        return 0;
    }
    return p;
}

static GLuint utex(GLenum internal, int w, int h)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, (GLint)internal, w, h, 0, GL_RED_INTEGER,
                 internal == GL_R8UI ? GL_UNSIGNED_BYTE : GL_UNSIGNED_SHORT, NULL);
    return t;
}

static GLuint ssbo(size_t bytes)
{
    GLuint b;
    glGenBuffers(1, &b);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)bytes, NULL, GL_DYNAMIC_DRAW);
    return b;
}

int m2video_init(int gamma)
{
    V.prog = link(kVs, kTileFs);
    V.polyProg = link(kPolyVs, kPolyFs);
    V.hudProg = link(kVs, kHudFs);
    if (!V.prog || !V.polyProg || !V.hudProg) return 0;
    V.uRes = glGetUniformLocation(V.prog, "uRes");
    V.uEx = glGetUniformLocation(V.prog, "uEx");
    V.pWide = glGetUniformLocation(V.polyProg, "uWide");
    V.pRes = glGetUniformLocation(V.polyProg, "uRes");
    V.pEx = glGetUniformLocation(V.polyProg, "uEx");
    V.pDither = glGetUniformLocation(V.polyProg, "uDither");
    V.pFilter = glGetUniformLocation(V.polyProg, "uFilter");
    V.pAniso = glGetUniformLocation(V.polyProg, "uAniso");
    V.hHud = glGetUniformLocation(V.hudProg, "uHud");
    V.hCls = glGetUniformLocation(V.hudProg, "uCls");
    V.hClP = glGetUniformLocation(V.hudProg, "uClP");
    V.hClS = glGetUniformLocation(V.hudProg, "uClS");
    V.hClR = glGetUniformLocation(V.hudProg, "uClR");
    V.hRes = glGetUniformLocation(V.hudProg, "uRes");
    V.hEx = glGetUniformLocation(V.hudProg, "uEx");
    V.uSheet = glGetUniformLocation(V.prog, "uSheet");
    V.uPanoRows = glGetUniformLocation(V.prog, "uPanoRows");
    V.uPanoStart = glGetUniformLocation(V.prog, "uPanoStart");
    V.uPal = glGetUniformLocation(V.prog, "uPal");
    V.uXlat = glGetUniformLocation(V.prog, "uXlat");
    V.uHigh = glGetUniformLocation(V.prog, "uHigh");
    V.uGamma = glGetUniformLocation(V.prog, "uGamma");
    V.pPal = glGetUniformLocation(V.polyProg, "uPal");
    V.pXlat = glGetUniformLocation(V.polyProg, "uXlat");
    V.pGamma = glGetUniformLocation(V.polyProg, "uGamma");
    V.pLog2 = glGetUniformLocation(V.polyProg, "uLog2");
    V.pCrtc = glGetUniformLocation(V.polyProg, "uCrtc");
    V.pPass = glGetUniformLocation(V.polyProg, "uPass");
    V.pInfo = glGetUniformLocation(V.polyProg, "uInfo");
    glGenTextures(1, &V.infoTex);
    glGenTextures(1, &V.infoCopy);
    glGenVertexArrays(1, &V.vao);
    V.tiles = ssbo(0x10000 + 0x8000);   /* tile RAM, then the sky panorama (64 rows x 256 names) */
    V.tex0 = ssbo(0x200000);
    V.tex1 = ssbo(0x200000);
    V.luma = ssbo(0x8000);
    V.tex2 = ssbo(0x200000);
    V.tex3 = ssbo(0x200000);
    V.luma1 = ssbo(0x8000);
    glGenBuffers(1, &V.polyInfo);
    glGenVertexArrays(1, &V.polyVao);
    glGenBuffers(1, &V.polyVbo);
    glBindVertexArray(V.polyVao);
    glBindBuffer(GL_ARRAY_BUFFER, V.polyVbo);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (const void *)0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (const void *)(3 * sizeof(float)));
    glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (const void *)(5 * sizeof(float)));
    glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, 7 * sizeof(float), (const void *)(6 * sizeof(float)));
    glEnableVertexAttribArray(3);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(2);
    glBindVertexArray(0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    V.sheet = utex(GL_R8UI, 1024, 1024);
    V.pal = utex(GL_R16UI, 0x2000, 2);   /* row 1: bank 1 */
    V.xlat = utex(GL_R16UI, 256, 192);   /* rows 96-191: bank 1 */
    V.clsTex = utex(GL_R8UI, 62, 48);
    /* frame (sized in m2video_frame) and the native-resolution HUD layer */
    glGenTextures(1, &V.fboTex);
    glGenFramebuffers(1, &V.fbo);
    glGenTextures(1, &V.hudTex);
    glBindTexture(GL_TEXTURE_2D, V.hudTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 496, 384, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &V.hudFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, V.hudFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, V.hudTex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { fprintf(stderr, "video: framebuffer incomplete\n"); return 0; }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!V.wide_w) m2video_config(496, 0, 1);
    if (!V.options_set) { V.dither = 1; V.filter = 1; V.aniso = 1; }   /* defaults when no settings were given */
    V.lin = calloc(1, 1024 * 1024);
    V.last_char = calloc(1, 0x80000);
    V.gamma = gamma;
    return 1;
}

/* char RAM: 8x8 tiles, 4 bits per pixel, 32 bytes per tile, pixels MSB-first within each u16 */
static void decode_chars(const uint8_t *chr)
{
    const uint16_t *w = (const uint16_t *)chr;
    for (int c = 0; c < 0x4000; c++) {
        if (!memcmp(chr + c * 32, V.last_char + c * 32, 32)) continue;
        memcpy(V.last_char + c * 32, chr + c * 32, 32);
        int ox = (c >> 7) * 8, oy = (c & 127) * 8;
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                V.lin[(oy + y) * 1024 + ox + x] = (uint8_t)((w[c * 16 + y * 2 + (x >> 2)] >> (12 - 4 * (x & 3))) & 15);
    }
}

static void *grow(void *p, size_t *cap, size_t need, size_t elem)
{
    if (need <= *cap) return p;
    size_t n = *cap ? *cap : 4096;
    while (n < need) n *= 2;
    *cap = n;
    return realloc(p, n * elem);
}

static const M2Frame *sort_frame;
/* draw order = the reverse of MAME's render_polygons order (window high->low, z low->high, newest first) */
static int draw_cmp(const void *a, const void *b)
{
    const M2Poly *p = &sort_frame->polys[*(const int *)a], *q = &sort_frame->polys[*(const int *)b];
    if (p->window != q->window) return p->window < q->window ? -1 : 1;
    if (p->zsort != q->zsort) return p->zsort > q->zsort ? -1 : 1;
    return *(const int *)a < *(const int *)b ? -1 : 1;
}

/* Widescreen, race HUD only: while the radar (the game's small 3D window) is in the frame, the tiles written by
 * the game's race HUD routines go to the screen edges; every other tile, and every frame without the radar,
 * is drawn where the game puts it. Routines are identified by the return address in the frame that wrote the
 * tile (traced in a race, 2026-11-28): */
#if defined(M2_MANX) || defined(M2_DAYTONA)   /* Manx TT, Daytona: HUD not traced; drawn where the game puts it */
static const struct { uint32_t writer; uint8_t side; } kRaceHudWriters[] = { { 0xFFFFFFFF, 2 } };
#define RACE_LABELS 0xFFFFFFFF
#elif defined(M2_DX)   /* Motor Raid DX: the same routines, found by matching code windows against the Twin program */
static const struct { uint32_t writer; uint8_t side; } kRaceHudWriters[] = {
    { 0x03B398, 1 }, { 0x03B774, 1 }, { 0x03B90C, 1 }, { 0x03BAA8, 1 },   /* lap time, lap, stage (cols 0-20) */
    { 0x0245C0, 1 },                                                      /* radar grid */
    { 0x218B58, 1 },                                                      /* TURBO */
    { 0x03BF84, 3 }, { 0x03B8E4, 3 },                                     /* position (cols 47-62) */
    { 0x0954DC, 3 }, { 0x09561C, 3 }, { 0x095640, 3 },                    /* speedometer */
};
#define RACE_LABELS 0x03B848
#else
static const struct { uint32_t writer; uint8_t side; } kRaceHudWriters[] = {
    { 0x038EA8, 1 }, { 0x039284, 1 }, { 0x03941C, 1 }, { 0x0395B8, 1 },   /* lap time, lap, stage (cols 0-20) */
    { 0x022100, 1 },                                                      /* radar grid */
    { 0x219548, 1 },                                                      /* TURBO */
    { 0x039A94, 3 }, { 0x0393F4, 3 },                                     /* position (cols 47-62) */
    { 0x0930BC, 3 }, { 0x0931FC, 3 }, { 0x093220, 3 },                    /* speedometer */
};
#define RACE_LABELS 0x039358   /* the label strip across the top: each label goes with its block below */
#endif
static int race_hud;   /* this frame has the radar */

static uint8_t race_writer_side(uint32_t w, int cx)
{
    for (size_t k = 0; k < sizeof kRaceHudWriters / sizeof kRaceHudWriters[0]; k++)
        if (kRaceHudWriters[k].writer == w) return kRaceHudWriters[k].side;
    if (w == RACE_LABELS) return cx <= 20 ? 1 : cx >= 47 ? 3 : 2;
    return 2;
}

/* side of the HUD cell under a screen point (pixels, y down) */
static int cell_side(int x, int y)
{
    if (x < 0 || x >= 496 || y < 0 || y >= 384) return 2;
    return V.cls[47 - (y >> 3)][x >> 3];
}

/* screen bounds of a polygon (pixels, y down); returns whether all its points are nearer than z 1 */
static int poly_bounds(const M2Poly *p, int crtc_x, int crtc_y, float b[4])
{
    int near_all = 1;
    b[0] = b[2] = 1e9f; b[1] = b[3] = -1e9f;
    for (int k = 0; k < p->n; k++) {
        float z = p->z[k] > 1e-6f ? p->z[k] : 1e-6f;
        float x = (float)(crtc_x + p->center[0]) + p->x[k] / z;
        float y = (float)(384 - p->center[1] + crtc_y) - p->y[k] / z;
        if (x < b[0]) b[0] = x;
        if (x > b[1]) b[1] = x;
        if (y < b[2]) b[2] = y;
        if (y > b[3]) b[3] = y;
        if (p->z[k] >= 1.0f) near_all = 0;
    }
    return near_all;
}

/* x shift of a polygon: the radar's window, and 3D drawn on the race HUD (speedometer needle: projected from a
 * centre away from the middle; turbo bar: the same, centre at the screen's left edge), go with the side that
 * most of the race HUD cells under them have. (The turbo bar's projection centre, 0,368, lies one line below
 * the TURBO tiles, so a single point is not enough: traced 2026-11-28.) */
static int hud_poly_shift(const M2Poly *p, int crtc_x, int crtc_y)
{
    if (V.ex == 0 || !race_hud) return 0;
    float b[4];
    if (p->viewport[2] - p->viewport[0] < 480) {
        b[0] = (float)(p->viewport[0] + crtc_x); b[1] = (float)(p->viewport[2] + crtc_x);
        b[2] = (float)(384 - p->viewport[3] + crtc_y); b[3] = (float)(384 - p->viewport[1] + crtc_y);
    } else {
        int is_near = poly_bounds(p, crtc_x, crtc_y, b);
        if (!is_near && p->center[0] + crtc_x >= 208 && p->center[0] + crtc_x <= 288) return 0;
    }
    int x0 = (int)b[0] >> 3, x1 = (int)b[1] >> 3, y0 = (int)b[2] >> 3, y1 = (int)b[3] >> 3, n1 = 0, n3 = 0;
    if (x0 < 0) x0 = 0;
    if (x1 > 61) x1 = 61;
    if (y0 < 0) y0 = 0;
    if (y1 > 47) y1 = 47;
    for (int cy = y0; cy <= y1; cy++)
        for (int cx = x0; cx <= x1; cx++) {
            uint8_t k = V.cls[47 - cy][cx];
            if (k == 1) n1++;
            else if (k == 3) n3++;
        }
    return n1 > n3 ? -V.ex : n3 > n1 ? V.ex : 0;
}

static int build_polygons(const M2Video *in)
{
    const M2Frame *f = in->frame;
    if (!f || f->count == 0) return 0;
    V.order = grow(V.order, &V.ocap, (size_t)f->count, sizeof(int));
    for (int i = 0; i < f->count; i++) V.order[i] = i;
    sort_frame = f;
    qsort(V.order, (size_t)f->count, sizeof(int), draw_cmp);
    V.info = grow(V.info, &V.icap, (size_t)f->count * 12, sizeof(int32_t));
    V.verts = grow(V.verts, &V.vcap, (size_t)f->count * 6 * 3 * 7, sizeof(float));
    size_t nv = 0;
    /* the wheels', then the car shadows' triangles go after all others (passes of their own); k stays the game's order */
    for (int pass = 0; pass < 3; pass++) {
    if (pass == 1) V.nv_main = (int)nv;
    if (pass == 2) V.nv_wheel = (int)nv;
    for (int k = 0; k < f->count; k++) {
        const M2Poly *p = &f->polys[V.order[k]];
        if ((pass == 0 && (p->layer == 2 || p->layer == 4)) || (pass == 1 && p->layer != 4) || (pass == 2 && p->layer != 2)) continue;
        int32_t *I = &V.info[k * 12];
        I[0] = p->th[0] | (p->th[1] << 16);
        I[1] = p->th[2] | (p->th[3] << 16);
        I[2] = p->luma;
        I[3] = p->texlod;
        int shift = hud_poly_shift(p, in->crtc_x, in->crtc_y);
        I[4] = p->center[0] + shift; I[5] = p->center[1]; I[6] = p->bank; I[7] = p->layer | (p->window << 4);
        /* MAME: rectangle(vp0 + xoffs, vp2 + xoffs, 384 - vp3 + yoffs, 384 - vp1 + yoffs), clipped to the screen */
        int x0 = p->viewport[0] + in->crtc_x + shift, x1 = p->viewport[2] + in->crtc_x + shift;
        int y0 = 384 - p->viewport[3] + in->crtc_y, y1 = 384 - p->viewport[1] + in->crtc_y;
        I[8] = x0 < -V.ex ? -V.ex : x0; I[9] = x1 > 495 + V.ex ? 495 + V.ex : x1; I[10] = y0 < 0 ? 0 : y0; I[11] = y1 > 383 ? 383 : y1;
        for (int t = 1; t + 1 < p->n; t++) {
            int idx[3] = { 0, t, t + 1 };
            for (int j = 0; j < 3; j++) {
                float *o = &V.verts[nv * 7];
                int i = idx[j];
                o[0] = p->x[i]; o[1] = p->y[i]; o[2] = p->z[i];
                o[3] = p->u[i] * 0.125f; o[4] = p->v[i] * 0.125f;
                o[5] = (float)k;
                o[6] = p->lum[i];
                nv++;
            }
        }
    }
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, V.polyInfo);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)((size_t)f->count * 12 * sizeof(int32_t)), V.info, GL_STREAM_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, V.polyVbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(nv * 7 * sizeof(float)), V.verts, GL_STREAM_DRAW);
    return (int)nv;
}

void m2video_options(int dither, int filter, int aniso)
{
    V.aniso = aniso < 1 ? 1 : aniso > 16 ? 16 : aniso;
    V.dither = dither;
    V.options_set = 1;
    V.filter = filter;
}

void m2video_config(int wide_w, float aspect, int res)
{
    V.aspect = aspect > 0 ? aspect : (float)((wide_w < 496 ? 496 : wide_w) / 384.0);
    if (wide_w < 496) wide_w = 496;
    V.wide_w = (wide_w + 1) & ~1;
    V.ex = (V.wide_w - 496) / 2;
    V.res_set = res;
    m2geo_wide_extra = V.ex;
}

/* HUD layer cell sides (rows bottom-up): while the radar is shown, a cell whose front HUD tile was written by a
 * race HUD routine goes to that routine's side; everything else is centred. The race HUD layers are not
 * scrolled, so only unscrolled layers are looked at (cell = tile). */
static void classify_hud(const M2Video *in)
{
    const M2Frame *f = in->frame;
    memset(V.cls, 2, sizeof V.cls);
    race_hud = 0;
    if (V.ex == 0 || !f || !in->tile_writer) return;
    for (int i = 0; i < f->count && !race_hud; i++)
        if (f->polys[i].viewport[2] - f->polys[i].viewport[0] < 480) race_hud = 1;
    if (!race_hud) return;
    const uint16_t *tw = (const uint16_t *)in->tile_ram;
    for (int cy = 0; cy < 48; cy++)
        for (int cx = 0; cx < 62; cx++) {
            /* on each of the cell's 8 lines, the front visible high-priority tile, with the same visibility as the
             * tile shader (layer off, window mask per line and 8 pixels; blank characters show what is behind).
             * The cell goes to a race HUD side only if that is what shows on every line where anything shows. */
            int side = 0, other = 0;
            for (int y = cy * 8; y < cy * 8 + 8; y++)
                for (int L = 0; L < 4; L++) {   /* layer 0 is drawn in front */
                    uint16_t h = tw[0x5000 + L], v = tw[0x5004 + L], ctrl = tw[0x5004 + (L & 2)];
                    if ((v & 0x8000) || (ctrl & 0x6000) || (h & 0x8000) || (h & 0x1ff) || (v & 0x1ff)) continue;
                    uint16_t m = tw[(L >= 2 ? 0x6800 : 0x6000) + y * 4 + (cx >> 4)];
                    if (L & 1) m = (uint16_t)~m;
                    if (m & (0x8000u >> (cx & 15))) continue;
                    int i = L * 0x1000 + cy * 64 + cx;
                    uint16_t name = tw[i];
                    if (!(name & 0x8000) || !(name & 0x3fff)) continue;
                    const uint8_t *ch = in->char_ram + (name & 0x3fff) * 32;
                    int ink = 0;
                    for (int b = 0; b < 32 && !ink; b++) ink = ch[b] != 0;
                    if (!ink) continue;
                    uint8_t k = race_writer_side(in->tile_writer[i], cx);
                    if (k == 2) other = 1;
                    else side = k;
                    break;
                }
            if (side && !other) V.cls[47 - cy][cx] = (uint8_t)side;
        }
}

void m2video_frame(const M2Video *in, int win_w, int win_h)
{
    /* frame size: wide_w x 384 native pixels, times the internal scale (0 = follow the window) */
    int res = V.res_set;
    if (res <= 0) {
        int dh = win_h;
        if (win_h * V.aspect > win_w) dh = (int)(win_w / V.aspect);
        res = (dh + 383) / 384;
    }
    if (res < 1) res = 1;
    if (res > 8) res = 8;
    if (res != V.res || V.fb_w != V.wide_w * res) {
        V.res = res;
        V.fb_w = V.wide_w * res;
        V.fb_h = 384 * res;
        glBindTexture(GL_TEXTURE_2D, V.fboTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, V.fb_w, V.fb_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glBindFramebuffer(GL_FRAMEBUFFER, V.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, V.fboTex, 0);
        GLuint it[2] = { V.infoTex, V.infoCopy };
        for (int i = 0; i < 2; i++) {
            glBindTexture(GL_TEXTURE_2D, it[i]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, V.fb_w, V.fb_h, 0, GL_RGBA, GL_FLOAT, NULL);
        }
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, V.infoTex, 0);
        { const GLenum one = GL_COLOR_ATTACHMENT0; glDrawBuffers(1, &one); }
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) fprintf(stderr, "video: framebuffer incomplete (%dx%d)\n", V.fb_w, V.fb_h);
    }
    decode_chars(in->char_ram);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, V.tiles);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 0x10000, in->tile_ram);
    if (in->pano) glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0x10000, (GLsizeiptr)in->pano_rows * 256 * 2, in->pano);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, V.sheet);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1024, 1024, GL_RED_INTEGER, GL_UNSIGNED_BYTE, V.lin);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, V.pal);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0x2000, 1, GL_RED_INTEGER, GL_UNSIGNED_SHORT, in->palette);
    if (in->manx_pal) glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 1, 0x2000, 1, GL_RED_INTEGER, GL_UNSIGNED_SHORT, in->manx_pal);
    glActiveTexture(GL_TEXTURE0 + 2);
    glBindTexture(GL_TEXTURE_2D, V.xlat);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 96, GL_RED_INTEGER, GL_UNSIGNED_SHORT, in->colorxlat);
    if (in->manx_xlat) glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 96, 256, 96, GL_RED_INTEGER, GL_UNSIGNED_SHORT, in->manx_xlat);

    /* HUD layer first, at native resolution, so its elements can be placed for the frame width */
    glBindFramebuffer(GL_FRAMEBUFFER, V.hudFbo);
    glViewport(0, 0, 496, 384);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(V.prog);
    glBindVertexArray(V.vao);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, V.tiles);
    glUniform1i(V.uSheet, 0);
    glUniform1i(V.uPal, 1);
    glUniform1i(V.uXlat, 2);
    glUniform1i(V.uGamma, V.gamma);
    glUniform1i(V.uRes, 1);
    glUniform1i(V.uEx, 0);
    glUniform1i(V.uHigh, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    classify_hud(in);
    {   /* Manx TT HEAD CAMERA: the flat dial cluster (cells 18-43 across, 34-47 down: the dial face, its panel and
         * lights, SHIFT and SPEED, measured from a race frame) follows the needle (src/video/m2geo.c) */
        extern int m2geo_cluster_on;
        if (m2geo_cluster_on)
            for (int cy = 34; cy < 48; cy++)
                for (int cx = 18; cx < 44; cx++) V.cls[47 - cy][cx] = 4;
    }
    glActiveTexture(GL_TEXTURE0 + 3);
    glBindTexture(GL_TEXTURE_2D, V.clsTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 62, 48, GL_RED_INTEGER, GL_UNSIGNED_BYTE, V.cls);
    glActiveTexture(GL_TEXTURE0 + 4);
    glBindTexture(GL_TEXTURE_2D, V.hudTex);

    glBindFramebuffer(GL_FRAMEBUFFER, V.fbo);
    glViewport(0, 0, V.fb_w, V.fb_h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);

    /* low-priority tiles (with the background colour) */
    glUseProgram(V.prog);
    glBindVertexArray(V.vao);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, V.tiles);
    glUniform1i(V.uSheet, 0);
    glUniform1i(V.uPal, 1);
    glUniform1i(V.uXlat, 2);
    glUniform1i(V.uGamma, V.gamma);
    glUniform1i(V.uRes, V.res);
    glUniform1i(V.uEx, V.ex);
    glUniform1i(V.uHigh, 0);
    glUniform1i(V.uPanoRows, in->pano ? in->pano_rows : 0);
    glUniform1i(V.uPanoStart, in->pano_start);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    /* polygons */
    int nv = build_polygons(in);
    if (nv > 0) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, V.tex0);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 0x200000, in->texram0);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, V.tex1);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 0x200000, in->texram1);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, V.luma);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 0x8000, in->lumaram);
        if (in->manx_texram0) {   /* bank 1 (stage 7): sent again only when the texture state changes */
            static const void *sent;
            if (sent != in->manx_texram1) {
                sent = in->manx_texram1;
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, V.tex2);
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 0x200000, in->manx_texram0);
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, V.tex3);
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 0x200000, in->manx_texram1);
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, V.luma1);
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 0x8000, in->manx_luma);
            }
        }
        glUseProgram(V.polyProg);
        glBindVertexArray(V.polyVao);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, V.polyInfo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, V.tex0);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, V.tex1);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, V.luma);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, V.tex2);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, V.tex3);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, V.luma1);
        glUniform1i(V.pPal, 1);
        glUniform1i(V.pXlat, 2);
        glUniform1i(V.pGamma, V.gamma);
        glUniform1iv(V.pLog2, 128, kLog2Table);
        glUniform2f(V.pCrtc, (float)in->crtc_x, (float)in->crtc_y);
        glUniform2f(V.pWide, (float)V.wide_w, (float)V.ex);
        glUniform1i(V.pRes, V.res);
        glUniform1i(V.pEx, V.ex);
        glUniform1i(V.pDither, V.dither);
        glUniform1i(V.pFilter, V.filter);
        glUniform1i(V.pAniso, V.aniso);
        if (V.dither == 0) { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); glDisablei(GL_BLEND, 1); }
        /* pass 0: everything but the car shadows, in the game's order, noting what each pixel shows */
        const GLenum both[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 }, one = GL_COLOR_ATTACHMENT0;
        const GLfloat zero[4] = { 0, 0, 0, 0 };
        glDrawBuffers(2, both);
        glClearBufferfv(GL_COLOR, 1, zero);
        glUniform1i(V.pPass, 0);
        glDrawArrays(GL_TRIANGLES, 0, V.nv_main);
        glActiveTexture(GL_TEXTURE0 + 5);
        glBindTexture(GL_TEXTURE_2D, V.infoCopy);
        glUniform1i(V.pInfo, 5);
        /* pass 2: the wheels (port extension), still noting what each pixel shows */
        if (V.nv_wheel > V.nv_main) {
            glCopyImageSubData(V.infoTex, GL_TEXTURE_2D, 0, 0, 0, 0, V.infoCopy, GL_TEXTURE_2D, 0, 0, 0, 0, V.fb_w, V.fb_h, 1);
            glUniform1i(V.pPass, 2);
            glDrawArrays(GL_TRIANGLES, V.nv_main, V.nv_wheel - V.nv_main);
        }
        glDrawBuffers(1, &one);
        /* pass 1: the car shadows (port extension) */
        if (nv > V.nv_wheel) {
            glCopyImageSubData(V.infoTex, GL_TEXTURE_2D, 0, 0, 0, 0, V.infoCopy, GL_TEXTURE_2D, 0, 0, 0, 0, V.fb_w, V.fb_h, 1);
            glUniform1i(V.pPass, 1);
            glDrawArrays(GL_TRIANGLES, V.nv_wheel, nv - V.nv_wheel);
        }
        glDisable(GL_BLEND);
    }

    /* high-priority tiles: the HUD layer, element by element */
    glUseProgram(V.hudProg);
    glBindVertexArray(V.vao);
    glUniform1i(V.hHud, 4);
    glUniform1i(V.hCls, 3);
    glUniform1i(V.hRes, V.res);
    glUniform1i(V.hEx, V.ex);
    {   /* the cluster's pivot is the needle's hub, measured at layer pixel (244, 328 down) */
        extern int m2geo_cluster_on;
        extern float m2geo_cluster[4];
        if (m2geo_cluster_on) {
            glUniform2f(V.hClP, 244.0f, 384.0f - 328.0f);
            glUniform2f(V.hClS, m2geo_cluster[0], m2geo_cluster[1]);
            glUniform2f(V.hClR, cosf(m2geo_cluster[2]) / m2geo_cluster[3], sinf(m2geo_cluster[2]) / m2geo_cluster[3]);
        } else {
            glUniform2f(V.hClP, 0, 0);
            glUniform2f(V.hClS, 0, 0);
            glUniform2f(V.hClR, 1, 0);
        }
    }
    glDrawArrays(GL_TRIANGLES, 0, 3);

    /* scale to the window, keeping the frame's shape (bars fill the rest) */
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, win_w, win_h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    int dw = win_w, dh = (int)(win_w / V.aspect + 0.5f);
    if (dh > win_h) { dh = win_h; dw = (int)(win_h * V.aspect + 0.5f); }
    int dx = (win_w - dw) / 2, dy = (win_h - dh) / 2;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, V.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBlitFramebuffer(0, 0, V.fb_w, V.fb_h, dx, dy, dx + dw, dy + dh, GL_COLOR_BUFFER_BIT,
                      V.fb_h > dh ? GL_LINEAR : GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/* The last frame at its native size (frame width x 384), bottom-up BGRA rows, for the DX cabinet visualizer's
 * screen (work/export/dx_cabinet/visualizer). Returns 0 if it does not fit in cap bytes. */
int m2video_native_frame(uint8_t *bgra, size_t cap, int *w, int *h)
{
    static GLuint fbo, tex;
    static int tw;
    if ((size_t)V.wide_w * 384 * 4 > cap || !V.fb_w) return 0;
    if (!fbo || tw != V.wide_w) {
        tw = V.wide_w;
        if (!tex) glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, 384, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        if (!fbo) glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, V.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glBlitFramebuffer(0, 0, V.fb_w, V.fb_h, 0, 0, tw, 384, GL_COLOR_BUFFER_BIT, V.fb_h > 384 ? GL_LINEAR : GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, tw, 384, 0x80E1 /* GL_BGRA */, GL_UNSIGNED_BYTE, bgra);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    *w = tw; *h = 384;
    return 1;
}
