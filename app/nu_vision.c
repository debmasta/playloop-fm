/* SPDX-License-Identifier: GPL-3.0-only
 * NUAGE FM-1: VISION, the cloud as light. Every live grain is a spot of light on a glowing screen; the screen keeps
 * an afterglow (TRAIL), is fed back on itself (ZOOM, TURN) and lights the grains bigger or smaller (GLOW). The
 * picture is 120 x 120, an 8-bit light each, doubled on the 240 x 240 screen; the two 1-bit planes give four
 * shades a band, and an ordered dither between them gives the steps in between.
 *
 *   modes   CLOUD   x: where the grain reads in the sound, y: its pitch (the sound's ghost behind)
 *           ORBIT   the sound around a circle, a ring a stream; pitch pulls the ring in or out
 *           RAIN    grains fall from the top: the cloud's history runs down the screen
 *           THREAD  one beam visits every live grain in turn: a line from grain to grain
 *   colours PAPER (pink to blue, dark grains: the cloud page's), ROSE, NIGHT, DAWN (rose to night), ASH */
#include "nu.h"
#include "pl_gfx.h"
#include "pl_port.h"
#include "pl_math.h"

#define VW 120
#define VH 120
#define VC 60

static uint8_t vb[2][VW * VH] PL_POOL;
static uint8_t cur;
static uint8_t gam[256], gam_ok;
static float trail = 0.6f, zoom = 0.0f, turn = 0.0f, glow = 0.5f;   /* zoom, turn: -1..1 */
static int mode, color;
static float punch, last_out;
static uint32_t frame;

static const char *const MODES[4] = {"CLOUD", "ORBIT", "RAIN", "THREAD"};
static const char *const COLORS[5] = {"PAPER", "ROSE", "NIGHT", "DAWN", "ASH"};

const char *nu_vision_mode_name(void) { return MODES[mode]; }
const char *nu_vision_color_name(void) { return COLORS[color]; }
void nu_vision_mode(int d) { mode = (mode + d % 4 + 8) & 3; }
void nu_vision_color(int d) { color = (color + d % 5 + 10) % 5; }
void nu_vision_kick(void) { punch = 1.0f; }

static float bip(float v, int d) { return pl_clampf(v + (float)d * 0.02f, -1.0f, 1.0f); }
void nu_vision_knob(int k, int d)
{
    if (k == 0) trail = pl_clampf(trail + (float)d * 0.01f, 0.0f, 1.0f);
    if (k == 1) zoom = bip(zoom, d);
    if (k == 2) turn = bip(turn, d);
    if (k == 3) glow = pl_clampf(glow + (float)d * 0.01f, 0.0f, 1.0f);
}

const char *nu_vision_names(int k, char *val, int cap)
{
    static const char *const N[4] = {"TRAIL", "ZOOM", "TURN", "GLOW"};
    float v = k == 0 ? trail : k == 1 ? zoom : k == 2 ? turn : glow;
    if (k == 1 || k == 2) g_fmt(val, cap, "%+d", (int)(v * 100.0f));
    else g_fmt(val, cap, "%d", (int)(v * 100.0f + 0.5f));
    return N[k];
}

/* ---------------------------------------------------------------- the light */
static inline void add(uint8_t *b, int x, int y, int v)
{
    int t;
    if ((unsigned)x >= VW || (unsigned)y >= VH || v <= 0) return;
    t = b[y * VW + x] + v;
    b[y * VW + x] = (uint8_t)(t > 255 ? 255 : t);
}

static void spot(uint8_t *b, float fx, float fy, float lum)
{
    int r = 1 + (int)(glow * 3.0f), x0 = (int)fx, y0 = (int)fy, x, y, rr = (r + 1) * (r + 1);
    int L = (int)(lum * (90.0f + glow * 165.0f));
    for (y = -r; y <= r; y++)
        for (x = -r; x <= r; x++) {
            int d = x * x + y * y;
            if (d < rr) add(b, x0 + x, y0 + y, L * (rr - d) / rr);
        }
}

static void beam(uint8_t *b, float x0, float y0, float x1, float y1, float lum)
{
    float dx = x1 - x0, dy = y1 - y0, len = pl_absf(dx) > pl_absf(dy) ? pl_absf(dx) : pl_absf(dy);
    int n = (int)len + 1, i, L;
    /* the beam's time is the same everywhere: a long line is a thread, a short one burns */
    L = (int)(lum * (60.0f + glow * 140.0f) * pl_clampf(24.0f / (len + 8.0f), 0.25f, 1.5f));
    for (i = 0; i <= n; i++) {
        float t = (float)i / (float)n;
        add(b, (int)(x0 + dx * t + 0.5f), (int)(y0 + dy * t + 0.5f), L);
    }
}

/* the old picture into the new: dimmed (TRAIL), scaled (ZOOM, a kick), turned (TURN), bilinear */
static void feedback(const uint8_t *src, uint8_t *dst)
{
    float decay = 1.0f - 1.0f / (1.6f + trail * trail * 70.0f);
    float sc = 1.0f + zoom * 0.035f + punch * 0.05f, an = turn * 0.06f;
    float c = pl_fsin01(pl_wrap01(an * 0.15915494f + 0.25f)) / sc, s = pl_fsin01(pl_wrap01(an * 0.15915494f)) / sc;
    int dk = (int)(decay * 256.0f), x, y, shift = mode == 2 ? 1 : 0;
    if (zoom == 0.0f && turn == 0.0f && punch < 0.01f && !shift) {
        for (x = 0; x < VW * VH; x++) dst[x] = (uint8_t)((src[x] * dk) >> 8);
        return;
    }
    {
        int ca = (int)(c * 65536.0f), sa = (int)(s * 65536.0f);
        for (y = 0; y < VH; y++) {
            int dy = y - VC - shift;
            int sx = VC * 65536 + (-sa) * dy - ca * VC, sy = VC * 65536 + ca * dy - sa * VC;   /* at x = 0 */
            uint8_t *o = dst + y * VW;
            for (x = 0; x < VW; x++, sx += ca, sy += sa) {
                int ix = sx >> 16, iy = sy >> 16, fx = (sx >> 8) & 255, fy = (sy >> 8) & 255, v;
                if ((unsigned)ix >= VW - 1 || (unsigned)iy >= VH - 1) { o[x] = 0; continue; }
                {
                    const uint8_t *p = src + iy * VW + ix;
                    int a = p[0] + (((p[1] - p[0]) * fx) >> 8), b2 = p[VW] + (((p[VW + 1] - p[VW]) * fx) >> 8);
                    v = a + (((b2 - a) * fy) >> 8);
                }
                o[x] = (uint8_t)((v * dk) >> 8);
            }
        }
    }
}

static void place(const nu_grain_view_t *g, float *x, float *y)
{
    if (mode == 1) {
        float a = g->pos - 0.25f, r = 20.0f + (float)g->stream * 9.0f + g->semis * 0.5f + g->pan * 3.0f;
        *x = VC + r * pl_fsin01(pl_wrap01(a + 0.25f));
        *y = VC + r * pl_fsin01(pl_wrap01(a));
    } else if (mode == 2) {
        *x = 4.0f + g->pos * 112.0f;
        *y = 3.0f + (float)g->stream * 1.5f;
    } else {
        *x = 4.0f + g->pos * 112.0f;
        *y = VC - g->semis * 1.6f + g->pan * 10.0f + ((float)g->stream - 1.5f) * 4.0f;
    }
}

static void ghost(uint8_t *b)       /* the sound behind the cloud, faint */
{
    int c;
    if (SND.len < 2u) return;
    for (c = 0; c < VW - 8; c++) {
        int w = c * NU_WAVE_W / (VW - 8), y0 = VC - ((int)nu_wave_hi[w] - 128) * 40 / 128, y1 = VC - ((int)nu_wave_lo[w] - 128) * 40 / 128, y;
        for (y = y0; y <= y1; y++) { uint8_t *p = b + y * VW + 4 + c; if (*p < 14) *p = 14; }
    }
}

/* ---------------------------------------------------------------- onto the screen */
#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
static const uint8_t PAL[6][4][3] = {
    {{247, 214, 224}, {214, 166, 188}, {120, 78, 100}, {27, 20, 23}},     /* PAPER, top */
    {{22, 14, 18}, {96, 46, 70}, {200, 124, 154}, {250, 222, 232}},       /* ROSE */
    {{10, 16, 26}, {36, 62, 92}, {118, 166, 204}, {222, 236, 246}},       /* NIGHT */
    {{0}},                                                                 /* DAWN: ROSE to NIGHT */
    {{28, 28, 34}, {86, 86, 104}, {168, 166, 188}, {238, 234, 242}},      /* ASH */
    {{211, 230, 243}, {160, 182, 206}, {70, 92, 120}, {27, 36, 48}},      /* PAPER, bottom */
};
static void palettes(void)
{
    int b, k;
    for (b = 0; b < GH / 8; b++) {
        int t = b * 256 / (GH / 8 - 1);
        const uint8_t (*A)[3] = PAL[color == 3 ? 1 : color], (*B)[3] = PAL[color == 0 ? 5 : color == 3 ? 2 : color];
        for (k = 0; k < 4; k++) {
            int r = A[k][0] + (((int)B[k][0] - A[k][0]) * t >> 8), g = A[k][1] + (((int)B[k][1] - A[k][1]) * t >> 8),
                bl = A[k][2] + (((int)B[k][2] - A[k][2]) * t >> 8);
            g_band_pal[b][k] = RGB(r, g, bl);
        }
    }
    g_color_on = 1;
}

static const uint8_t BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
static void show(const uint8_t *b)
{
    int Y, X;
    for (Y = 0; Y < GH; Y++) {
        const uint8_t *row = b + (Y >> 1) * VW, *by = BAYER[Y & 3];
        uint8_t *p0 = g_fb + Y * GSTRIDE, *p1 = g_fb2 + Y * GSTRIDE;
        for (X = 0; X < GW; X += 8) {
            int i, m0 = 0, m1 = 0;
            for (i = 0; i < 8; i++) {
                int q = (gam[row[(X + i) >> 1]] * 3 + by[i & 3] * 16 + 8) >> 8;
                m0 = (m0 << 1) | (q & 1);
                m1 = (m1 << 1) | (q >> 1);
            }
            p0[X >> 3] = (uint8_t)m0;
            p1[X >> 3] = (uint8_t)m1;
        }
    }
}

void nu_vision_frame(int moving)
{
    nu_grain_view_t gv[NU_GRAINS];
    uint8_t *src = vb[cur], *dst = vb[cur ^ 1];
    int i, n;
    float out = nu_out_level();
    if (!gam_ok) {
        for (i = 0; i < 256; i++) gam[i] = (uint8_t)(255.0f * pl_powf((float)i / 255.0f, 0.62f) + 0.5f);
        gam_ok = 1;
    }
    frame++;
    /* a kick in the output punches the zoom */
    if (out > last_out * 1.6f + 0.08f) punch = pl_clampf(out * 1.5f, 0.3f, 1.0f);
    last_out = out;
    if (!moving) { palettes(); show(src); return; }     /* frozen: the picture holds, as a photo */
    feedback(src, dst);
    punch *= 0.82f;
    if (mode == 0 || mode == 3) ghost(dst);
    n = nu_grain_info(gv, NU_GRAINS);
    {
        float lx = 0.0f, ly = 0.0f;
        for (i = 0; i < n; i++) {
            float x, y, lum = gv[i].env * pl_clampf(gv[i].amp * 2.2f, 0.15f, 1.0f);
            place(&gv[i], &x, &y);
            if (mode == 3) { if (i) beam(dst, lx, ly, x, y, lum); else spot(dst, x, y, lum * 0.6f); }
            else spot(dst, x, y, lum * (gv[i].back ? 0.7f : 1.0f));
            lx = x; ly = y;
        }
    }
    cur ^= 1;
    palettes();
    show(dst);
}
