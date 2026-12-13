/* Model 2 geometrizer and 3D rasterizer front end, structured as MAME's model2_v.cpp:
 * geo_* commands push words into the raster state machine (model2_3d_push), which builds,
 * culls and clips polygons (model2_3d_process_polygon). Coordinates cross between the two
 * stages as (float bits >> 8), exactly as MAME passes them. Geometry/raster state persists
 * across frames; only the per-frame values are reset at the start of each parse. */
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "m2geo.h"

typedef struct { float x, y, z; } V3;
typedef struct { float x, y, z, u, v, l; } PV;   /* l: SMOOTH SHADING corner brightness (-1 = flat) */
typedef struct { V3 n; float d; } Plane;

static inline float u2f(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static inline uint32_t f2u(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }

/* ---------------- state ---------------- */
static struct {
    float matrix[12];
    V3 light, focus;
    float lod;
    uint32_t mode;
    struct { float diffuse, ambient, spec_scale; uint32_t spec_control; } tp[32];
    float coef[32];
    uint32_t pram0[0x8000], pram1[0x8000];   /* slow / fast polygon RAM */
} G = { .focus = { 1, 1, 1 } };

static struct {
    uint32_t cb[32];
    int idx, cmd, reverse, center_sel;
    int viewport[4], center[4][2];
    Plane clip[4][4];
    int32_t z_adjust;
    int layer;   /* port extension: the polygon being processed, for M2Poly.layer */
    float polygon_z;
    int cur_window;
    uint16_t texture_ram[0x10000], log_ram[0x8000];
    uint32_t master_z_clip;
} R;

static const M2GeoSources *S;
static M2Frame *F;
int m2geo_wide_extra;   /* widescreen: pixels added each side of full-width viewports */
int m2geo_shallow_fill;
/* HEAD CAMERA (Manx TT, graphics menu ONBOARD RIDER): the player's head is drawn by the game but not by us; its
 * matrix (the model's place relative to the game's camera) moves the next frame's view into the head.
 * The player's rider routines write the list words with these return addresses (measured with M2_GEOTRACE:
 * 0x51330 called from 0x4B288 in a race, 0x58670 called from 0x4B664 in attract mode) and draw the parts in list
 * order: the head (entry 2 of every list in the part table 0x42920) is their third object */
int m2geo_head_cam;
int m2geo_head_tilt = 0;
int m2geo_head_smooth = 1;   /* graphics menu HEAD SMOOTHING: 0 off, 1 low, 2 medium, 3 high */   /* degrees up (graphics menu HEAD TILT, the user's to set) */
int m2geo_onboard_frame;   /* set by the game patch when this frame drew the player's rider in the on-bike view */
static int head_on;   /* this frame: on-bike view with the player's rider */
static int head_part;   /* the player's rider parts seen so far this frame */
float m2geo_head_mat[12];   /* this frame's head matrix (head_prescan) */
int m2geo_head_seen;
static float head_raw[12];   /* the matrix the game sent, before the head correction */
static float head_corr[12];
static int head_corr_on;
static float bike_mat[12];
static int hud_win;   /* this frame's list has reached the HUD's 3D window (written by 0x29C18): not corrected */
float m2geo_dial_mat[12];   /* the tachometer needle (first HUD object, polygons 0x82DA22) */
int m2geo_dial_seen;
/* HEAD CAMERA: the needle is moved with the view like the bike (the user's choice); the flat dial cluster around
 * it follows the needle's move on screen: its shift (pixels, y up), turn (radians) and size, measured from the
 * needle's origin with and without the correction (src/video/m2video.c) */
int m2geo_cluster_on;
float m2geo_cluster[4];   /* this frame's bike body matrix (head_prescan) */
static int head_gap = 1;   /* no head last frame: the next one sets the reference pose */

static void mat_mul(float *o, const float *a, const float *b)   /* o = a after b (both in the 0x0B layout) */
{
    float r[12];
    for (int j = 0; j < 3; j++)
        for (int i = 0; i < 3; i++)
            r[3 * j + i] = a[i] * b[3 * j] + a[3 + i] * b[3 * j + 1] + a[6 + i] * b[3 * j + 2];
    for (int i = 0; i < 3; i++) r[9 + i] = a[i] * b[9] + a[3 + i] * b[10] + a[6 + i] * b[11] + a[9 + i];
    memcpy(o, r, sizeof r);
}

/* the view correction from the head's matrix H (q = A p + t, model to camera): camera space to head space */
int m2geo_rider_motion;   /* the player rider's motion (0x579670), set by the game patch with m2geo_onboard_frame */
int m2geo_rider_blend;    /* its blend step (0x57967C: 1-7 blending into the motion, 8 done), same patch */
int m2geo_head_correction(float *c, const float *h)
{
    /* The head is taken relative to the bike body (O = B^-1 H), smoothed there (HEAD SMOOTHING: each frame the
     * followed head moves this part of the way to the real one) and put back through this frame's bike: the game's
     * on-bike camera rides a cushion (its height +0x12C of the bike, up to 12.5, through 0x3DD18, and pitch from
     * +0x138 / +0x13C) that moves it against the bike in single steps, which the view must not follow.
     * The view sits at the head and looks the way the head turns away from its riding pose, measured relative to
     * the bike (motion 1: columns (0 0.66 0.75), (0 -0.75 0.66), (1 0 0); the bike's own axes are the game
     * camera's), so riding looks straight along the bike. During the start (motion 12, the rider standing: head
     * turned about 22 degrees up from riding) the view keeps the riding pose. */
    static const float follow[4] = { 1.0f, 0.5f, 0.3f, 0.15f };
    static const float ride[3][3] = { { 0.0f, 0.0f, 1.0f }, { 0.66f, -0.75f, 0.0f }, { 0.75f, 0.66f, 0.0f } };   /* [row][column] */
    static float sm[12];
    float k = follow[m2geo_head_smooth & 3], o[12], s3[3][3], rv[3][3], a[3][3], r[3][3], t[3];
    const float *b = bike_mat;
    for (int j = 0; j < 3; j++)   /* O = B^-1 H: transposed rotation of B times (H - tB) */
        for (int i = 0; i < 3; i++) o[3 * j + i] = b[3 * i] * h[3 * j] + b[3 * i + 1] * h[3 * j + 1] + b[3 * i + 2] * h[3 * j + 2];
    float d[3] = { h[9] - b[9], h[10] - b[10], h[11] - b[11] };
    for (int i = 0; i < 3; i++) o[9 + i] = b[3 * i] * d[0] + b[3 * i + 1] * d[1] + b[3 * i + 2] * d[2];
    const int gap = head_gap;
    if (gap) memcpy(sm, o, sizeof sm);
    else for (int i = 0; i < 12; i++) sm[i] += k * (o[i] - sm[i]);
    head_gap = 0;
    for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++) s3[i][j] = sm[3 * j + i];
    for (int j = 0; j < 3; j++) {   /* the smoothed rotation: columns unit length and square again */
        for (int q = 0; q < j; q++) {
            float e = s3[0][j] * s3[0][q] + s3[1][j] * s3[1][q] + s3[2][j] * s3[2][q];
            for (int i = 0; i < 3; i++) s3[i][j] -= e * s3[i][q];
        }
        float l = sqrtf(s3[0][j] * s3[0][j] + s3[1][j] * s3[1][j] + s3[2][j] * s3[2][j]);
        if (l > 0) for (int i = 0; i < 3; i++) s3[i][j] /= l;
    }
    /* the view's turn in the bike's frame: the head's pose times the riding pose's inverse; the start: none */
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) rv[i][j] = m2geo_rider_motion == 12 ? (i == j) : s3[i][0] * ride[j][0] + s3[i][1] * ride[j][1] + s3[i][2] * ride[j][2];
    /* The tuck (motion 1, riding straight) lowers the head against the bike (measured: height 7.28 against 7.95 and
     * 8.23 leaning in motions 3 and 6, pitch 1.5 degrees against 4.3 and 7.7) and tucks between corners are short
     * (a median 22 frames), which made the view bob. The view's height (y, z against the bike) and pitch keep their
     * value from before the tuck for its first 60 frames (1 s, the user's choice) and, when the tuck ends sooner,
     * until the game's blend out of it is done (step 0x57967C back at 8). Otherwise they follow the head heavily
     * damped (each frame 2% of the way, about 0.8 s to two thirds: the user's choice), so the tuck going down and
     * up is slow. Roll and turn always follow the head with HEAD SMOOTHING. */
    static float hs[3];   /* the held pitch (radians), y, z */
    static int tuck_frames, release;
    float f0 = rv[0][2], f1 = rv[1][2], f2 = rv[2][2];   /* the view's forward axis in the bike's frame */
    const float now[3] = { atan2f(f1, sqrtf(f0 * f0 + f2 * f2)), sm[10], sm[11] };
    tuck_frames = m2geo_rider_motion == 1 && !gap ? tuck_frames + 1 : 0;
    if (tuck_frames > 60) release = 0;
    else if (tuck_frames > 0) release = 1;
    else if (m2geo_rider_blend >= 8) release = 0;
    const int hold = !gap && (tuck_frames > 0 ? tuck_frames <= 60 : release);
    if (gap) memcpy(hs, now, sizeof hs);
    else if (!hold) for (int i = 0; i < 3; i++) hs[i] += 0.02f * (now[i] - hs[i]);
    float ty = sm[10], tz = sm[11];
    if (hs[0] != now[0] || hs[1] != now[1] || hs[2] != now[2]) {
        /* the pitch: every axis turned about the level axis across the forward one (bike y x forward), which keeps
         * the turn and the roll around the forward axis */
        float ax[3] = { f2, 0.0f, -f0 }, l = sqrtf(f2 * f2 + f0 * f0);
        if (l > 1e-6f) {
            ax[0] /= l; ax[2] /= l;
            const float an = now[0] - hs[0], ca = cosf(an), sa = sinf(an);
            for (int j = 0; j < 3; j++) {
                const float v[3] = { rv[0][j], rv[1][j], rv[2][j] };
                const float cr[3] = { ax[1] * v[2] - ax[2] * v[1], ax[2] * v[0] - ax[0] * v[2], ax[0] * v[1] - ax[1] * v[0] };
                const float dp = ax[0] * v[0] + ax[1] * v[1] + ax[2] * v[2];
                for (int i = 0; i < 3; i++) rv[i][j] = v[i] * ca + cr[i] * sa + ax[i] * dp * (1.0f - ca);
            }
        }
        ty = hs[1]; tz = hs[2];
    }
    {   /* roll damped (each frame 8% of the way, about 0.2 s to two thirds: the user's choice; the lean measured up to
         * about 39 degrees against the bike): the roll is the up axis's angle around the forward one from level
         * (bike y square to forward); every axis is turned around the forward axis by the damped minus the real roll */
        static float rs;
        const float fw[3] = { rv[0][2], rv[1][2], rv[2][2] };
        float lv[3] = { -fw[0] * fw[1], 1.0f - fw[1] * fw[1], -fw[2] * fw[1] }, ll = sqrtf(lv[0] * lv[0] + lv[1] * lv[1] + lv[2] * lv[2]);
        if (ll > 1e-6f) {
            for (int i = 0; i < 3; i++) lv[i] /= ll;
            const float sd[3] = { fw[1] * lv[2] - fw[2] * lv[1], fw[2] * lv[0] - fw[0] * lv[2], fw[0] * lv[1] - fw[1] * lv[0] };
            const float roll = atan2f(rv[0][1] * sd[0] + rv[1][1] * sd[1] + rv[2][1] * sd[2], rv[0][1] * lv[0] + rv[1][1] * lv[1] + rv[2][1] * lv[2]);
            if (gap) rs = roll;
            else rs += 0.08f * remainderf(roll - rs, 6.2831853f);
            const float an = remainderf(rs - roll, 6.2831853f), ca = cosf(an), sa = sinf(an);
            for (int j = 0; j < 3; j++) {
                const float v[3] = { rv[0][j], rv[1][j], rv[2][j] };
                const float cr[3] = { fw[1] * v[2] - fw[2] * v[1], fw[2] * v[0] - fw[0] * v[2], fw[0] * v[1] - fw[1] * v[0] };
                const float dp = fw[0] * v[0] + fw[1] * v[1] + fw[2] * v[2];
                for (int i = 0; i < 3; i++) rv[i][j] = v[i] * ca + cr[i] * sa + fw[i] * dp * (1.0f - ca);
            }
        }
    }
    /* in camera space: A = B's rotation times that, at B (head place) */
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) a[i][j] = b[i] * rv[0][j] + b[3 + i] * rv[1][j] + b[6 + i] * rv[2][j];
    for (int i = 0; i < 3; i++) t[i] = b[i] * sm[9] + b[3 + i] * ty + b[6 + i] * tz + b[9 + i];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) r[i][j] = a[j][i];   /* the view: A^T (q - t) */
    /* tilted up by HEAD TILT degrees: camera y is up (the window's top clip plane is at viewport[3]),
     * so y' = cos y - sin z, z' = sin y + cos z */
    const float ct = cosf(m2geo_head_tilt * 0.017453293f), st = sinf(m2geo_head_tilt * 0.017453293f);
    for (int j = 0; j < 3; j++) { float y = r[1][j], z = r[2][j]; r[1][j] = ct * y - st * z; r[2][j] = st * y + ct * z; }
    for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++) c[3 * j + i] = r[i][j];
    for (int i = 0; i < 3; i++) c[9 + i] = -(r[i][0] * t[0] + r[i][1] * t[1] + r[i][2] * t[2]);
    return 1;
}

static void head_matrix(void)   /* G.matrix from the game's matrix, through the head correction */
{
    if (head_corr_on) mat_mul(G.matrix, head_corr, head_raw);
    else memcpy(G.matrix, head_raw, sizeof head_raw);
}
int m2geo_smooth_shading;
int m2geo_log_objects;
static float vlum[4] = { -1, -1, -1, -1 };   /* SMOOTH SHADING: the corners of the polygon being pushed (v0..v3) */   /* graphics option SHALLOW ROAD: drop a polygon as facing away only when its corners agree */

/* ---------------- helpers ---------------- */
static void xform_point(V3 *p, const float *m)
{
    V3 q = { p->x * m[0] + p->y * m[3] + p->z * m[6] + m[9],
             p->x * m[1] + p->y * m[4] + p->z * m[7] + m[10],
             p->x * m[2] + p->y * m[5] + p->z * m[8] + m[11] };
    *p = q;
}
static void xform_vec(V3 *p, const float *m)
{
    V3 q = { p->x * m[0] + p->y * m[3] + p->z * m[6], p->x * m[1] + p->y * m[4] + p->z * m[7], p->x * m[2] + p->y * m[5] + p->z * m[8] };
    *p = q;
}
static float dot3(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 cross3(V3 v0, V3 v1, V3 v2)
{
    V3 p1 = { v1.x - v0.x, v1.y - v0.y, v1.z - v0.z }, p2 = { v2.x - v0.x, v2.y - v0.y, v2.z - v0.z };
    V3 r = { p1.y * p2.z - p1.z * p2.y, p1.z * p2.x - p1.x * p2.z, p1.x * p2.y - p1.y * p2.x };
    return r;
}
static void normalize3(V3 *v)
{
    float n = sqrtf(v->x * v->x + v->y * v->y + v->z * v->z);
    if (n != 0) { float o = 1.0f / n; v->x *= o; v->y *= o; v->z *= o; }
}
static int sext12(uint32_t v) { v &= 0xfff; return (v & 0x800) ? -(int)(0x800 - (v & 0x7ff)) : (int)v; }
static int sext5(uint32_t v) { v &= 0x1f; return (v & 0x10) ? (int)v - 0x20 : (int)v; }

/* 1.8.23 float to 4.12 float, as MAME float_to_zval */
static uint16_t float_to_zval(float f, int32_t z_adjust)
{
    int32_t fpint = (int32_t)f2u(f);
    int32_t exponent = ((fpint >> 23) & 0xff) - ((z_adjust >> 23) & 0xff);
    uint32_t mantissa = (uint32_t)fpint & 0x7fffff;
    mantissa += 0x400;
    if (mantissa > 0x7fffff) { exponent++; mantissa = (mantissa & 0x7fffff) >> 1; }
    mantissa >>= 11;
    if (fpint < 0) return 0;
    if (exponent < -12) return 0;
    if (exponent < 0) return (uint16_t)((mantissa | 0x1000) >> -exponent);
    if (exponent < 15) return (uint16_t)(((exponent + 1) << 12) | mantissa);
    return 0xffff;
}

static int clip_polygon(const PV *v, int n, PV *out, Plane pl)
{
    int count = 0;
    float curdot = v[0].x * pl.n.x + v[0].y * pl.n.y + v[0].z * pl.n.z;
    int curin = curdot >= pl.d;
    for (int i = 0; i < n; i++) {
        const PV *cur = &v[i], *nxt = &v[(i + 1) % n];
        if (curin) out[count++] = *cur;
        float nextdot = nxt->x * pl.n.x + nxt->y * pl.n.y + nxt->z * pl.n.z;
        int nextin = nextdot >= pl.d;
        if (curin != nextin && !isnan(curdot) && !isnan(nextdot)) {
            float s = (pl.d - curdot) / (nextdot - curdot);
            PV o = { cur->x + (nxt->x - cur->x) * s, cur->y + (nxt->y - cur->y) * s, cur->z + (nxt->z - cur->z) * s,
                     cur->u + (nxt->u - cur->u) * s, cur->v + (nxt->v - cur->v) * s, cur->l + (nxt->l - cur->l) * s };
            out[count++] = o;
        }
        curdot = nextdot;
        curin = nextin;
    }
    return count;
}

static uint8_t cur_bank;   /* bank of the object being parsed (M2GEO_BANK1_WORD) */
static uint32_t log_oba;   /* diagnostic: the object being parsed (M2_OBJLOG) */
/* Port extension, car shadows (src/video/m2video.c draws them in a pass of their own): the object being parsed
 * is a car shadow. Daytona USA lists them from four routines, traced 2026-12-12 in a race: 0x78B4 the player's
 * car, 0x898C, 0x8D84 and 0x9160 the others. */
static int obj_shadow;
static int last_ground;
/* Port extension, wheels against car bodies (src/video/m2video.c wheel pass): the object being parsed is a car
 * body (3) or wheels (4). Daytona USA, traced 2026-12-12: race, player car body 0x7D7C, wheels 0x810C 0x8198
 * 0x8210 0x8288; other cars body 0x8808, all four wheels 0x882C; car select body 0x226978, wheels listed by a
 * routine called from 0x226994. */
static int obj_class;

static uint16_t tex16(uint32_t addr)
{
    return (addr & 0x800000) ? R.texture_ram[addr & 0xffff] : S->texture_rom[addr & S->texture_rom_mask];
}

/* ---------------- raster: polygon processing ---------------- */
static void process_polygon(int nv, uint32_t attr)
{
    PV v[4];
    uint32_t *cb = R.cb;
    v[1].x = u2f(cb[2] << 8); v[1].y = u2f(cb[3] << 8); v[1].z = u2f(cb[4] << 8);
    v[0].x = u2f(cb[5] << 8); v[0].y = u2f(cb[6] << 8); v[0].z = u2f(cb[7] << 8);
    v[2].x = u2f(cb[11] << 8); v[2].y = u2f(cb[12] << 8); v[2].z = u2f(cb[13] << 8);
    if (nv == 4) { v[3].x = u2f(cb[14] << 8); v[3].y = u2f(cb[15] << 8); v[3].z = u2f(cb[16] << 8); }
    else { cb[14] = cb[11]; cb[15] = cb[12]; cb[16] = cb[13]; }
    for (int i = 0; i < 4; i++) v[i].l = vlum[i];

    float min_z = v[0].z, max_z = v[0].z;
    for (int i = 1; i < nv; i++) { if (v[i].z < min_z) min_z = v[i].z; if (v[i].z > max_z) max_z = v[i].z; }

    for (int i = 0; i < nv; i++) {
        v[i].v = tex16(cb[0] + 2u * (uint32_t)i);
        v[i].u = tex16(cb[0] + 2u * (uint32_t)i + 1);
    }
    cb[0] += (uint32_t)nv * 2;
    uint16_t th[4];
    for (int i = 0; i < 4; i++) th[i] = tex16(cb[1] + (uint32_t)i);
    cb[1] += (uint32_t)(sext5(attr >> 12) * 4);
    uint8_t luma = (cb[9] >> 15) & 0xff;
    int32_t texlod = (int32_t)((cb[10] >> 8) & 0x7f80) - 0x3f80;
    texlod += R.log_ram[cb[10] & 0x7fff];

    int cull = 0;
    if (((attr >> 17) & 1) == 0 && (cb[9] & 0x00800000)) cull = 1;
    if (((attr >> 8) & 3) == 0) cull = 1;
    if (R.master_z_clip != 0xff && (int32_t)(1.0 / min_z) > (int32_t)R.master_z_clip) cull = 1;
    if (max_z < 0) cull = 1;

    float zvalue;
    switch ((attr >> 10) & 3) {
    case 0: zvalue = R.polygon_z; break;
    case 1: zvalue = min_z; break;
    case 2: zvalue = max_z; break;
    default: zvalue = 1e10f; break;
    }
    R.polygon_z = zvalue;
    /* ground for the shadow pass: what the game sorts by its far corner (mode 2: road, walls, terrain) and the
     * double-sided polygons it sorts by the near corner (mode 1 with attr bit 17: the course's decals, skid marks;
     * not translucent ones, th0 bit 15: tyre spray);
     * cars and other objects are mode 1, single-sided (every polygon of a race frame checked, 2026-12-12) */
    {
        uint32_t zm = (attr >> 10) & 3;
        int ground = zm == 2 || (zm == 1 && ((attr >> 17) & 1) && !(th[0] & 0x8000)) || (zm == 0 && last_ground);
        last_ground = ground;
        R.layer = obj_shadow ? 2 : obj_class ? obj_class : ground ? 1 : 0;
    }
    if (m2geo_log_objects)   /* diagnostic: every polygon's sort data */
    {
        float sx0 = 1e9f, sx1 = -1e9f, sy0 = 1e9f, sy1 = -1e9f;
        for (int i = 0; i < nv; i++) if (v[i].z > 0) {
            float sx = v[i].x / v[i].z, sy = v[i].y / v[i].z;
            if (sx < sx0) sx0 = sx; if (sx > sx1) sx1 = sx; if (sy < sy0) sy0 = sy; if (sy > sy1) sy1 = sy;
        }
        fprintf(stderr, "poly obj %08x attr %08x zmode %u cull %d min %g max %g key %04x th0 %04x scr %.1f %.1f %.1f %.1f\n", log_oba, attr,
                (attr >> 10) & 3, cull, (double)min_z, (double)max_z, float_to_zval(zvalue, R.z_adjust), tex16(cb[1]),
                (double)sx0, (double)sx1, (double)sy0, (double)sy1);
        fprintf(stderr, "pv %d", nv);
        for (int i = 0; i < nv; i++) fprintf(stderr, " %.3f %.3f %.4f", (double)(v[i].x / v[i].z), (double)(v[i].y / v[i].z), (double)v[i].z);
        fprintf(stderr, "\n");
    }

    if (!cull) {
        PV a[8], b[8];
        int n = nv;
        memcpy(a, v, sizeof(PV) * (size_t)nv);
        for (int pl = 0; pl < 4; pl++) {
            n = clip_polygon(a, n, b, R.clip[R.center_sel][pl]);
            memcpy(a, b, sizeof(PV) * (size_t)n);
        }
        if (head_corr_on && !hud_win && n > 2) {   /* HEAD CAMERA: a near plane 0.75 units in front of the eye (the user's
                                                    * choice), so the rider's own body close to it is cut, not drawn huge */
            const Plane near_pl = { { 0.0f, 0.0f, 1.0f }, 0.75f };
            n = clip_polygon(a, n, b, near_pl);
            memcpy(a, b, sizeof(PV) * (size_t)n);
        }
        if (n > 2) {
            if (F->count == F->cap) {
                F->cap = F->cap ? F->cap * 2 : 4096;
                F->polys = realloc(F->polys, sizeof(M2Poly) * (size_t)F->cap);
            }
            M2Poly *p = &F->polys[F->count++];
            p->n = n;
            for (int i = 0; i < n; i++) { p->x[i] = a[i].x; p->y[i] = a[i].y; p->z[i] = a[i].z; p->u[i] = a[i].u; p->v[i] = a[i].v; p->lum[i] = a[i].l; }
            memcpy(p->th, th, sizeof th);
            p->luma = luma;
            p->texlod = texlod;
            p->bank = cur_bank;
            for (int i = 0; i < 4; i++) p->viewport[i] = (int16_t)R.viewport[i];
            p->center[0] = (int16_t)R.center[R.center_sel][0];
            p->center[1] = (int16_t)R.center[R.center_sel][1];
            p->zsort = float_to_zval(zvalue, R.z_adjust);
            p->window = (uint16_t)R.cur_window;
            p->layer = (uint8_t)R.layer;
        }
    }
    switch ((attr >> 8) & 3) {
    case 0: case 2: for (int i = 0; i < 6; i++) cb[2 + i] = cb[11 + i]; break;
    case 1: for (int i = 0; i < 3; i++) cb[5 + i] = cb[11 + i]; break;
    case 3: for (int i = 0; i < 3; i++) cb[2 + i] = cb[14 + i]; break;
    }
}

/* ---------------- raster: input port (model2_3d_push) ---------------- */
static void push(uint32_t in)
{
    if (R.cmd == 0) {
        R.cmd = (int)(in & 0x0f);
        R.idx = 0;
        if (R.cmd == 1) { R.reverse = (in >> 4) & 1; R.center_sel = (in >> 6) & 3; }
        return;
    }
    R.cb[R.idx++] = in;
    switch (R.cmd) {
    case 0x00:
        break;
    case 0x01: {
        if (R.idx < 9) return;
        uint32_t attr = R.cb[8];
        if ((attr & 3) == 0) { R.cmd = 0; return; }
        if (attr & 1) { if (R.idx < 17) return; process_polygon(4, attr); }
        else { if (R.idx < 14) return; process_polygon(3, attr); }
        R.idx = 8;
        break;
    }
    case 0x03: {
        if (R.idx < 6) return;
        R.viewport[0] = sext12(R.cb[0] >> 12); R.viewport[1] = sext12(R.cb[0]);
        R.viewport[2] = sext12(R.cb[1] >> 12); R.viewport[3] = sext12(R.cb[1]);
        /* widescreen: open full-screen views out sideways (the clip planes follow) */
        if (R.viewport[2] - R.viewport[0] >= 480) { R.viewport[0] -= m2geo_wide_extra; R.viewport[2] += m2geo_wide_extra; }
        for (int i = 0; i < 4; i++) {
            R.center[i][0] = sext12(R.cb[2 + i] >> 12);
            R.center[i][1] = sext12(R.cb[2 + i]);
            float l = (float)(R.center[i][0] - R.viewport[0]), r = (float)(R.viewport[2] - R.center[i][0]);
            float t = (float)(R.viewport[3] - R.center[i][1]), b = (float)(R.center[i][1] - R.viewport[1]);
            R.clip[i][0].n = (V3){ 1.0f / hypotf(1.0f, l), 0.0f, l / hypotf(1.0f, l) };
            R.clip[i][1].n = (V3){ -1.0f / hypotf(-1.0f, r), 0.0f, r / hypotf(-1.0f, r) };
            R.clip[i][2].n = (V3){ 0.0f, -1.0f / hypotf(-1.0f, t), t / hypotf(-1.0f, t) };
            R.clip[i][3].n = (V3){ 0.0f, 1.0f / hypotf(1.0f, b), b / hypotf(1.0f, b) };
        }
        R.cmd = 0;
        break;
    }
    case 0x04:
        if (R.idx < 2) return;
        if (R.cb[1] > 0 && R.idx >= 3) {
            uint32_t address = R.cb[0];
            if (address & 0x800000) R.texture_ram[address & 0xffff] = (uint16_t)R.cb[2];
            else R.log_ram[address & 0x7fff] = (uint16_t)R.cb[2];
            R.cb[0]++;
            R.cb[1]--;
            R.idx--;
        }
        if (R.cb[1] == 0) R.cmd = 0;
        break;
    case 0x08:
        R.z_adjust = (int32_t)(R.cb[0] << 8);
        R.cmd = 0;
        break;
    default:
        /* MAME stops with a fatal error here; we drop the command and count it */
        F->unknown_ops++;
        R.cmd = 0;
        break;
    }
}

/* ---------------- geometry: object parsers (geo_parse_np/nn _ns/_s) ---------------- */
static void push_point(V3 p) { push(f2u(p.x) >> 8); push(f2u(p.y) >> 8); push(f2u(p.z) >> 8); }

static V3 read_point(const uint32_t **in)
{
    V3 p = { u2f((*in)[0]), u2f((*in)[1]), u2f((*in)[2]) };
    *in += 3;
    return p;
}

static void focus(V3 *p) { p->x *= G.focus.x; p->y *= G.focus.y; }

static float luminance(uint32_t attr, V3 normal, float dotl, float dotp, int specular)
{
    float lum = (dotl * dotp) < 0 ? 0.0f : fabsf(dotl);
    { static int ns = -1; if (ns < 0) ns = getenv("M2_NOSPEC") != NULL; if (ns) specular = 0; }   /* diagnostic */
    if (specular) {
        float spec = ((2 * dotl) * normal.z) - G.light.z;
        uint32_t sc = G.tp[(attr >> 18) & 0x1f].spec_control;
        if (spec < 0) spec = 0;
        if (sc == 0) spec = 0;
        if ((sc >> 1) != 0) spec *= spec;
        if ((sc >> 2) != 0) spec *= spec;
        if (((sc + 1) >> 3) != 0) spec *= spec;
        spec *= G.tp[(attr >> 18) & 0x1f].spec_scale;
        lum = (lum * G.tp[(attr >> 18) & 0x1f].diffuse) + G.tp[(attr >> 18) & 0x1f].ambient + spec;
    } else {
        lum = (lum * G.tp[(attr >> 18) & 0x1f].diffuse) + G.tp[(attr >> 18) & 0x1f].ambient;
    }
    if (lum < 0) lum = 0;
    if (lum > 255) lum = 255;
    return lum;
}

/* SMOOTH SHADING (graphics option, not the hardware: the polygon ROM holds one normal per face, and the
 * hardware lights each polygon with it, one brightness per polygon). Per object, a first pass collects at
 * every corner position (model space, exact) the face normals meeting there; a corner's normal is the sum
 * of those less than 90 degrees from the polygon's own (faces turned away keep a hard edge), lit by the
 * same formula. Measured on Segal's large models: hundreds of neighbouring faces are 50-90 degrees apart. */
#define SM_SLOTS 8192
static struct { uint32_t key[3]; int used; int n; float nrm[12][3]; } sm[SM_SLOTS];
static int sm_used[SM_SLOTS], sm_nused;

static int sm_find(const V3 *p, int add)
{
    uint32_t k[3] = { f2u(p->x), f2u(p->y), f2u(p->z) };
    uint32_t h = (k[0] * 73856093u ^ k[1] * 19349663u ^ k[2] * 83492791u) & (SM_SLOTS - 1);
    for (int t = 0; t < SM_SLOTS; t++, h = (h + 1) & (SM_SLOTS - 1)) {
        if (sm[h].used) { if (!memcmp(sm[h].key, k, sizeof k)) return (int)h; continue; }
        if (!add || sm_nused >= SM_SLOTS / 2) return -1;
        memcpy(sm[h].key, k, sizeof k); sm[h].used = 1; sm[h].n = 0; sm_used[sm_nused++] = (int)h;
        return (int)h;
    }
    return -1;
}

static void sm_add(const V3 *p, V3 n)
{
    int h = sm_find(p, 1);
    if (h >= 0 && sm[h].n < 12) { sm[h].nrm[sm[h].n][0] = n.x; sm[h].nrm[sm[h].n][1] = n.y; sm[h].nrm[sm[h].n][2] = n.z; sm[h].n++; }
}

/* model-space corner normal for a polygon with face normal f */
static V3 sm_normal(const V3 *p, V3 f)
{
    int h = sm_find(p, 0);
    V3 r = f;
    if (h < 0) return r;
    r.x = r.y = r.z = 0;
    for (int i = 0; i < sm[h].n; i++) {
        float d = sm[h].nrm[i][0] * f.x + sm[h].nrm[i][1] * f.y + sm[h].nrm[i][2] * f.z;
        if (d > 0.0f) { r.x += sm[h].nrm[i][0]; r.y += sm[h].nrm[i][1]; r.z += sm[h].nrm[i][2]; }   /* under 90 degrees */
    }
    float l = sqrtf(r.x * r.x + r.y * r.y + r.z * r.z);
    if (l < 1e-6f) return f;
    r.x /= l; r.y /= l; r.z /= l;
    return r;
}

static void smooth_prepass(const uint32_t *in, uint32_t count, int normals, const uint32_t *end)
{
    for (int i = 0; i < sm_nused; i++) sm[sm_used[i]].used = 0;
    sm_nused = 0;
    V3 p0 = read_point(&in), p1 = read_point(&in), r0 = p0, r1 = p1, r3 = p1, n = { 0, 0, 1 };
    for (uint32_t i = 0; i < count && in + 16 <= end; i++) {
        uint32_t attr = *in++;
        if (normals) n = read_point(&in);
        if ((attr & 3) == 0) break;
        if (!normals) in += 3;
        V3 p2 = read_point(&in), p3 = p2;
        if (attr & 1) p3 = read_point(&in); else in += 3;
        if (!normals) n = cross3(p0, p1, p2);
        float l = sqrtf(n.x * n.x + n.y * n.y + n.z * n.z);
        if (l > 1e-9f && ((attr >> 8) & 3)) {
            V3 f = { n.x / l, n.y / l, n.z / l };
            sm_add(&r1, f); sm_add(&r0, f); sm_add(&p2, f);
            if (attr & 1) sm_add(&p3, f);
        }
        r3 = (attr & 1) ? p3 : p2;
        switch ((attr >> 8) & 3) {
        case 0: case 2: r0 = p2; r1 = r3; break;
        case 1: r1 = p2; break;
        case 3: r0 = r3; break;
        }
        if (!normals) {
            switch ((attr >> 8) & 3) {
            case 0: case 2: p0 = p2; p1 = p3; break;
            case 1: p1 = p2; break;
            case 3: p0 = p3; break;
            }
        }
    }
}

static void parse_object(const uint32_t *in, uint32_t count, int normals, int specular, const uint32_t *end)
{
    V3 p0, p1, p2, p3, point, normal;
    point = read_point(&in); xform_point(&point, G.matrix); p0 = point; focus(&point); push_point(point);
    point = read_point(&in); xform_point(&point, G.matrix); p1 = point; focus(&point); push_point(point);
    V3 r0 = p0, r1 = p1, r3 = p1;   /* the rasterizer's vertex slots (process_polygon): first, second, fourth */
    const uint32_t *obj = in - 6;   /* the object's first point, for SMOOTH SHADING's model-space corners */
    V3 m0 = { u2f(obj[0]), u2f(obj[1]), u2f(obj[2]) }, m1 = { u2f(obj[3]), u2f(obj[4]), u2f(obj[5]) }, mr0 = m0, mr1 = m1, mr3 = m1;
    if (m2geo_smooth_shading) smooth_prepass(obj, count, normals, end);
    for (uint32_t i = 0; i < count && in + 16 <= end; i++) {
        uint32_t attr = *in++;
        push(attr & 0x0003ffff);
        if (normals) { normal = read_point(&in); xform_vec(&normal, G.matrix); }
        if ((attr & 3) == 0) break;
        if (!normals) in += 3;   /* skip normal */
        point = read_point(&in);
        xform_point(&point, G.matrix);
        p2 = point;
        if (!normals) { normal = cross3(p0, p1, p2); normalize3(&normal); }
        V3 mn = { 0, 0, 1 };   /* model-space face normal (SMOOTH SHADING) */
        if (m2geo_smooth_shading) {
            if (normals) { const uint32_t *q = in - 6; mn = (V3){ u2f(q[0]), u2f(q[1]), u2f(q[2]) }; }
            else mn = (V3){ 0, 0, 0 };
        }
        const uint32_t *mp = in - 3;   /* p2 in model space */
        V3 mp2 = { u2f(mp[0]), u2f(mp[1]), u2f(mp[2]) }, mp3 = mp2;
        if (attr & 1) mp3 = (V3){ u2f(in[0]), u2f(in[1]), u2f(in[2]) };
        float dotl = dot3(normal, G.light), dotp = dot3(normal, point);
        int away = dotp < 0;
        /* SHALLOW ROAD: the hardware takes "facing away" from the stored normal alone; seen nearly edge-on, a
         * slightly tilted stored normal drops polygons that do face the camera (gaps where a road crests).
         * With the option, a polygon is dropped only when the plane through its first three corners (as the
         * rasterizer holds them), oriented by the stored normal, faces away too. */
        V3 c2 = point;
        if (away && m2geo_shallow_fill) {
            /* the rasterizer's corners v0..v3 = r1, r0, p2, p3, drawn as triangles (v0, v1, v2) and (v0, v2, v3);
             * a quad is kept if either half faces the camera (crests make road quads non-planar) */
            V3 g = cross3(r1, r0, c2);
            if (dot3(g, normal) < 0) { g.x = -g.x; g.y = -g.y; g.z = -g.z; }
            if (dot3(g, c2) >= 0) away = 0;
            if (away && (attr & 1)) {
                const uint32_t *ahead = in;
                V3 c3 = read_point(&ahead);
                xform_point(&c3, G.matrix);
                V3 h = cross3(r1, c2, c3);
                if (dot3(h, normal) < 0) { h.x = -h.x; h.y = -h.y; h.z = -h.z; }
                if (dot3(h, c3) >= 0) away = 0;
            }
        }
        focus(&point);
        /* the lighting also reads the side from the stored normal (light and camera on opposite sides =
         * ambient only): a polygon kept by SHALLOW ROAD is lit as the front face it is */
        float side = (dotp < 0 && !away) ? -dotp : dotp;
        int32_t luma = (int32_t)luminance(attr, normal, dotl, side, specular) + (away ? 0x100 : 0);
        vlum[0] = vlum[1] = vlum[2] = vlum[3] = -1;
        if (m2geo_smooth_shading) {
            if (!normals) { V3 c = cross3(mr0, mr1, mp2); float l = sqrtf(dot3(c, c)); if (l > 1e-9f) { mn.x = c.x / l; mn.y = c.y / l; mn.z = c.z / l; } }
            float ml = sqrtf(dot3(mn, mn));
            if (ml > 1e-9f) {
                V3 f = { mn.x / ml, mn.y / ml, mn.z / ml };
                const V3 *corner[4] = { &mr1, &mr0, &mp2, &mp3 };
                for (int k = 0; k < 4; k++) {
                    V3 cn = sm_normal(corner[k], f);
                    xform_vec(&cn, G.matrix);
                    normalize3(&cn);
                    vlum[k] = luminance(attr, cn, dot3(cn, G.light), side, specular);
                }
            }
        }
        float distance = G.coef[attr >> 27] * fabsf(dotp) * G.lod;
        push((uint32_t)luma << 15);
        push(f2u(distance) >> 8);
        push_point(point);
        if (attr & 1) {
            point = read_point(&in); xform_point(&point, G.matrix); p3 = point; focus(&point); push_point(point);
        } else {
            in += 3;
            p3 = p2;
        }
        /* the rasterizer's slots for the next polygon: a triangle copies its third corner into the fourth */
        r3 = (attr & 1) ? p3 : c2;
        mr3 = (attr & 1) ? mp3 : mp2;
        switch ((attr >> 8) & 3) {
        case 0: case 2: mr0 = mp2; mr1 = mr3; break;
        case 1: mr1 = mp2; break;
        case 3: mr0 = mr3; break;
        }
        switch ((attr >> 8) & 3) {
        case 0: case 2: r0 = c2; r1 = r3; break;
        case 1: r1 = c2; break;
        case 3: r0 = r3; break;
        }
        if (!normals) {
            switch ((attr >> 8) & 3) {
            case 0: case 2: p0 = p2; p1 = p3; break;
            case 1: p1 = p2; break;
            case 3: p0 = p3; break;
            }
        }
    }
    vlum[0] = vlum[1] = vlum[2] = vlum[3] = -1;   /* other polygon sources stay flat */
    push(0);
}

/* ---------------- geometry: commands ---------------- */
static const uint32_t *geo_command(uint32_t op, const uint32_t *in, const uint32_t *end, int *done)
{
    switch ((op >> 23) & 0x1f) {
    case 0x00: push(op >> 23); break;   /* nop */
    case 0x01: case 0x11: {             /* object data */
        uint32_t tpa = in[0], tha = in[1], oba = in[2], obc = in[3];
        log_oba = oba;
#if defined(M2_DAYTONA)
        {
            extern uint32_t geo_chain[0x8000][4];
            const uint32_t *ch = geo_chain[(uint32_t)(in - 1 - S->bufferram) & 0x7fff];
            uint32_t w = ch[0];
            obj_shadow = w == 0x078b4 || w == 0x0898c || w == 0x08d84 || w == 0x09160;
            obj_class = (w == 0x07d7c || w == 0x08808 || w == 0x226978) ? 3
                      : (w == 0x0810c || w == 0x08198 || w == 0x08210 || w == 0x08288 || w == 0x0882c || ch[1] == 0x226994) ? 4 : 0;
        }
#endif
        if (m2geo_export) {   /* model export (M2_EXPORT): every object of the frame, with its matrix and lighting */
            extern uint32_t geo_chain[0x8000][4];
            const uint32_t *ch = geo_chain[(uint32_t)(in - 1 - S->bufferram) & 0x7fff];
            fprintf(m2geo_export, "obj %08x %u %08x %08x mode %x win %d by %05x %05x %05x m", oba, obc, tpa, tha, G.mode, R.cur_window,
                    ch[0], ch[1], ch[2]);
            for (int k = 0; k < 12; k++) fprintf(m2geo_export, " %.9g", (double)G.matrix[k]);
            fprintf(m2geo_export, " light %.9g %.9g %.9g\n", (double)G.light.x, (double)G.light.y, (double)G.light.z);
        }
        if (m2geo_log_objects) {   /* diagnostic: this frame's objects and the routines that listed them */
            extern uint32_t geo_chain[0x8000][4];
            const uint32_t *ch = geo_chain[(uint32_t)(in - 1 - S->bufferram) & 0x7fff];
            fprintf(stderr, "obj %08x count %5u tex %08x hdr %08x  by %05x %05x %05x  pos %g %g %g\n", oba, obc, tpa, tha,
                    ch[0], ch[1], ch[2], (double)G.matrix[9], (double)G.matrix[10], (double)G.matrix[11]);
        }
        if (hud_win && head_corr_on) {   /* the HUD's 3D window: only the needle moves with the head camera */
            if (oba == 0x0082da22) {
                float z0 = head_raw[11], z1 = G.matrix[11];
                if (z0 > 0 && z1 > 0) {
                    m2geo_cluster[0] = G.focus.x * (G.matrix[9] / z1 - head_raw[9] / z0);
                    m2geo_cluster[1] = G.focus.y * (G.matrix[10] / z1 - head_raw[10] / z0);
                    m2geo_cluster[2] = atan2f(G.matrix[1], G.matrix[0]) - atan2f(head_raw[1], head_raw[0]);
                    m2geo_cluster[3] = z0 / z1;
                    m2geo_cluster_on = 1;
                }
            } else memcpy(G.matrix, head_raw, sizeof head_raw);
        }
        if (hud_win && !m2geo_dial_seen && oba == 0x0082da22) {
            memcpy(m2geo_dial_mat, head_raw, sizeof head_raw);
            m2geo_dial_seen = 1;
        }
        if (m2geo_head_cam && head_on) {   /* the player's head: keep its matrix, do not draw it */
            extern uint32_t geo_chain[0x8000][4];
            uint32_t w = geo_chain[(uint32_t)(in - 1 - S->bufferram) & 0x7fff][0];
            if ((w == 0x4b28c || w == 0x4b668) && head_part++ == 2) {
                in += 4;
                break;
            }
        }
        in += 4;
        push(op >> 23); push(tpa); push(tha);
        const uint32_t *obp, *obend;
        if (oba & 0x01000000) { obp = &G.pram1[oba & 0x7fff]; obend = G.pram1 + 0x8000; }
        else if (oba & 0x00800000) { obp = &S->polygon_rom[oba & S->polygon_rom_mask]; obend = S->polygon_rom + S->polygon_rom_mask + 1; }
        else { obp = &G.pram0[oba & 0x7fff]; obend = G.pram0 + 0x8000; }
        if (obc == 0) obc = 0xfffff;
        cur_bank = (oba & 0x01800000) == 0x00800000 && (oba & 0x7fffff) >= M2GEO_BANK1_WORD;
        if (getenv("M2_TPLOG") && (G.mode & 1)) { static int lines; if (lines++ < 20) fprintf(stderr, "specular object: mode %x, %u words\n", G.mode, obc); }
        parse_object(obp, obc, (G.mode & 2) == 0, (G.mode & 1) != 0, obend);
        cur_bank = 0;
        break;
    }
    case 0x02: case 0x12: {             /* direct data */
        push((op >> 23) - 1);
        push(*in++); push(*in++);
        for (int i = 0; i < 6; i++) push((*in++) >> 8);
        uint32_t attr;
        while (in < end && ((attr = *in++) & 3) != 0) {
            push(attr & 0x00ffffff);
            push((*in++) >> 8);
            push((*in++) >> 8);
            for (int i = 0; i < 3; i++) push((*in++) >> 8);
            if (attr & 1) for (int i = 0; i < 3; i++) push((*in++) >> 8);
        }
        push(0);
        break;
    }
    case 0x03: case 0x13:               /* window data */
        {   /* the HUD's 3D window (dial, course map markers: written by 0x29C18) is not moved by the head camera */
            extern uint32_t geo_chain[0x8000][4];
            if (geo_chain[(uint32_t)(in - 1 - S->bufferram) & 0x7fff][0] == 0x29c18) hud_win = 1;
        }
        push(op >> 23);
        R.cur_window++;
        for (int i = 0; i < 6; i++) { uint32_t y = *in++; push(((y & 0x0fff0000) >> 4) | (y & 0xfff)); }
        break;
    case 0x04: {                        /* texture data write */
        push(op >> 23);
        push(*in++);
        uint32_t count = *in++;
        push(count);
        for (uint32_t i = 0; i < count && in < end; i++) push(*in++);
        break;
    }
    case 0x05: case 0x15: {             /* polygon data (to polygon RAM) */
        uint32_t address = *in++, count = *in++;
        uint32_t *p = (address & 0x01000000) ? G.pram1 : G.pram0;
        for (uint32_t i = 0; i < count && in < end; i++) p[(address + i) & 0x7fff] = *in++;
        break;
    }
    case 0x06: {                        /* texture parameters */
        uint32_t index = (*in++) >> 2, count = *in++;
        for (uint32_t i = 0; i < count && in + 1 < end; i++) {
            uint32_t prm = *in++;
            index &= 0x1f;
            G.tp[index].diffuse = (float)(prm & 0xff);
            G.tp[index].ambient = (float)((prm >> 8) & 0xff);
            G.tp[index].spec_control = (prm >> 24) & 0xff;
            G.tp[index].spec_scale = (float)((prm >> 16) & 0xff);
            G.coef[index] = u2f(*in++);
            if (getenv("M2_TPLOG")) {   /* diagnostic: lighting parameters as the game sets them */
                static uint32_t seen[32]; static int lines;
                if (seen[index] != prm + 1 && lines < 400) { lines++; seen[index] = prm + 1;
                    fprintf(stderr, "tp %2u: diffuse %3u ambient %3u spec_scale %3u spec_control %02x coef %g\n", index,
                            prm & 0xff, (prm >> 8) & 0xff, (prm >> 16) & 0xff, prm >> 24, (double)G.coef[index]); }
            }
            index = (index + 1) & 0x1f;
        }
        break;
    }
    case 0x07: case 0x17: G.mode = *in++; break;
    case 0x08: case 0x18: push(op >> 23); push((*in++) >> 8); break;
    case 0x09: case 0x19: G.focus.x = u2f(in[0]); G.focus.y = u2f(in[1]); in += 2; break;
    case 0x0a: case 0x1a: G.light = (V3){ u2f(in[0]), u2f(in[1]), u2f(in[2]) }; in += 3; break;
    case 0x0b: case 0x1b: for (int i = 0; i < 12; i++) head_raw[i] = u2f(in[i]); in += 12; head_matrix(); break;
    case 0x0c: case 0x1c: for (int i = 0; i < 3; i++) head_raw[9 + i] = u2f(in[i]); in += 3; head_matrix(); break;
    case 0x0d: in += 2; break;          /* data memory push: unsupported in MAME too */
    case 0x0e: {                        /* test: FIFO pattern, then ROM checksums (results only logged) */
        in += 32;
        uint32_t blocks = *in++;
        in += 3 * blocks;
        break;
    }
    case 0x0f: case 0x1f: push(0xff000000); *done = 1; return in;   /* end */
    case 0x10: in++; break;             /* dummy */
    case 0x14: {                        /* log data write */
        push(op >> 23);
        push(*in++);
        uint32_t count = *in++;
        push(count << 2);
        for (uint32_t i = 0; i < count && in < end; i++) {
            uint32_t d = *in++;
            push(d & 0xff); push((d >> 8) & 0xff); push((d >> 16) & 0xff); push((d >> 24) & 0xff);
        }
        break;
    }
    case 0x16: G.lod = u2f(*in++); break;
    case 0x1d: {                        /* code upload: skipped, as MAME */
        in++;
        uint32_t count = *in++;
        in += 3 * count;
        break;
    }
    case 0x1e: in++; break;             /* code jump */
    }
    return in;
}

/* HEAD CAMERA: this frame's head matrix, found before the frame is drawn (the list is walked as geo_command does,
 * keeping only the 0x0B / 0x0C matrix), so the whole frame is drawn from the head's place in this same frame */
static int head_prescan(const uint32_t *base, const uint32_t *in, const uint32_t *end, float *head)
{
    extern uint32_t geo_chain[0x8000][4];
    float m[12] = { 0 }, bikes[4][12];
    int part = 0, nb = 0;
    for (uint32_t n = 0; in < end && n < 0x8000; n++) {
        uint32_t op = *in++;
        if (op & 0x80000000u) { in = base + ((op & 0x1ffff) / 4); continue; }
        switch ((op >> 23) & 0x1f) {
        case 0x01: case 0x11: {
            uint32_t w = geo_chain[(uint32_t)(in - 1 - base) & 0x7fff][0];
            if (w == 0x302d8) { memcpy(bikes[nb & 3], m, sizeof m); nb++; }   /* the racer handler's own objects */
            if ((w == 0x4b28c || w == 0x4b668) && part == 0) {
                if (nb < 4) return 0;
                memcpy(bike_mat, bikes[(nb - 3) & 3], sizeof bike_mat);   /* 2nd of the last 4 */
            }
            if ((w == 0x4b28c || w == 0x4b668) && part++ == 2) { memcpy(head, m, sizeof m); return 1; }
            in += 4;
            break;
        }
        case 0x02: case 0x12: {
            in += 8;
            uint32_t attr;
            while (in < end && ((attr = *in++) & 3) != 0) in += (attr & 1) ? 8 : 5;
            break;
        }
        case 0x03: case 0x13: in += 6; break;
        case 0x04: { in++; uint32_t c = *in++; in += c; break; }
        case 0x05: case 0x15: { in++; uint32_t c = *in++; in += c; break; }
        case 0x06: { in++; uint32_t c = *in++; in += 2 * c; break; }
        case 0x07: case 0x17: case 0x08: case 0x18: case 0x10: case 0x16: case 0x1e: in++; break;
        case 0x09: case 0x19: case 0x0d: in += 2; break;
        case 0x0a: case 0x1a: in += 3; break;
        case 0x0b: case 0x1b: for (int i = 0; i < 12; i++) m[i] = u2f(in[i]); in += 12; break;
        case 0x0c: case 0x1c: for (int i = 0; i < 3; i++) m[9 + i] = u2f(in[i]); in += 3; break;
        case 0x0e: { in += 32; uint32_t b = *in++; in += 3 * b; break; }
        case 0x0f: case 0x1f: return 0;
        case 0x14: { in++; uint32_t c = *in++; in += c; break; }
        case 0x1d: { in++; uint32_t c = *in++; in += 3 * c; break; }
        default: break;
        }
    }
    return 0;
}

int m2geo_dump_frame = -1;   /* set by the host: dump this frame's commands */
uint32_t m2geo_course_cam[12];   /* capture */
int m2geo_trace_frame = -1;      /* capture: M2_GEOTRACE */
const uint16_t *m2geo_texture_ram(void) { return R.texture_ram; }   /* capture: geometrizer texture RAM (0x10000 u16) */
static int dump_left;

FILE *m2geo_export;
const uint32_t *m2geo_pram(int k) { return k ? G.pram1 : G.pram0; }   /* model export */

void m2geo_parse(const M2GeoSources *src, M2Frame *out)
{
    if (m2geo_export)   /* the texture parameters as the frame starts (op 0x0b may change them later in the list) */
        for (int k = 0; k < 32; k++)
            fprintf(m2geo_export, "tp %d %.9g %.9g\n", k, (double)G.tp[k].diffuse, (double)G.tp[k].ambient);
    static int parsed;
    if (parsed++ == m2geo_dump_frame) dump_left = 40;
    S = src;
    F = out;
    hud_win = 0;
    m2geo_dial_seen = 0;
    m2geo_cluster_on = 0;
    head_on = m2geo_onboard_frame;
    m2geo_onboard_frame = 0;
    head_corr_on = 0;
    m2geo_head_seen = 0;
    head_part = 0;
    if (m2geo_head_cam && head_on)
        m2geo_head_seen = head_prescan(src->bufferram, src->bufferram + ((src->read_start & 0x1ffff) / 4), src->bufferram + 0x8000, m2geo_head_mat);
    if (m2geo_head_seen) head_corr_on = m2geo_head_correction(head_corr, m2geo_head_mat);
    else head_gap = 1;
    F->count = 0;
    F->ops = F->unknown_ops = 0;
    R.polygon_z = 1e10f;
    R.cur_window = 0;
    R.master_z_clip = src->master_z_clip;
    const uint32_t *base = src->bufferram, *end = base + 0x8000;
    const uint32_t *in = base + ((src->read_start & 0x1ffff) / 4);
    int done = 0;
    for (uint32_t n = 0; !done && in < end && n < 0x8000; n++) {
        uint32_t op = *in++;
        if (op & 0x80000000u) { in = base + ((op & 0x1ffff) / 4); continue; }
        F->ops++;
        if (dump_left > 0) {   /* M2GEO_DUMP=n: print the first n commands of the next parsed frame */
            dump_left--;
            fprintf(stderr, "geo %05x op %02x:", (unsigned)((in - 1 - base) * 4), (op >> 23) & 0x1f);
            for (int k = 0; k < 12 && in + k < end; k++) fprintf(stderr, " %08x", in[k]);
            fprintf(stderr, "\n");
        }
        {   /* capture: keep the course camera (view matrix written by the course routine) of the last list */
            extern uint32_t geo_chain[0x8000][4];
            uint32_t o = (uint32_t)(in - 1 - base);
            if (((op >> 23) & 0x1f) == 0x0b && geo_chain[o][0] == 0x9b68c) memcpy(m2geo_course_cam, in, 48);
        }
        if (parsed - 1 == m2geo_trace_frame) {   /* capture (M2_GEOTRACE=<list>): each command with its writers, for tools/m2chars.py */
            extern uint32_t geo_chain[0x8000][4];
            uint32_t o = (uint32_t)(in - 1 - base), k = (op >> 23) & 0x1f;
            int nw = (k == 0x01 || k == 0x11) ? 4 : (k == 0x0b || k == 0x1b) ? 12 : (k == 0x0c || k == 0x1c) ? 3 : (k == 0x03 || k == 0x13) ? 6 : (k == 0x09 || k == 0x19) ? 2 : k == 0x06 ? 2 + 2 * (int)in[1] : (k == 0x07 || k == 0x17) ? 1 : (k == 0x0a || k == 0x1a) ? 3 : (k == 0x16) ? 1 : (k == 0x02 || k == 0x12) ? 8 : (k == 0x04) ? 3 : (k == 0x05 || k == 0x15) ? 2 : (k == 0x08 || k == 0x18) ? 1 : -1;
            if (nw > 0) {
                fprintf(stderr, "T %05x op %02x mode %u by %08x %08x %08x %08x :", o * 4, k, (unsigned)G.mode, geo_chain[o][0], geo_chain[o][1], geo_chain[o][2], geo_chain[o][3]);
                for (int j = 0; j < nw; j++) fprintf(stderr, " %08x", in[j]);
                fprintf(stderr, "\n");
            }
        }
        in = geo_command(op, in, end, &done);
        if (in > end) break;
    }
    F->windows = R.cur_window;
}
