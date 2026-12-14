/* NUAGE FM-1 on the computer: the app with a fake platform; screenshots (PPM) and the sound (WAV). */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include "nu.h"
#include "pl_app.h"
#include "pl_ui.h"
#include "pl_gfx.h"
#include "pl_platform.h"

void nu_app_input(const float *l, const float *r, int n);
int plat_flash_read(int s, uint32_t o, void *d, uint32_t n) { (void)s; (void)o; memset(d, 0xFF, n); return 0; }
int plat_flash_erase(int s) { (void)s; return 0; }
int plat_flash_prog(int s, uint32_t o, const void *src, uint32_t n) { (void)s; (void)o; (void)src; (void)n; return 0; }
static unsigned char fakeflash[300000]; static int saved;
int plat_snd_save(const void *h, uint32_t hn, const uint8_t *d, uint32_t n) { memcpy(fakeflash, h, hn); memcpy(fakeflash + 4096, d, n); saved = 1; return 0; }
int plat_snd_load(void *h, uint32_t hn, uint8_t *d, uint32_t n) { if (!saved) { memset(h, 0xFF, hn); return 0; } memcpy(h, fakeflash, hn); if (d) memcpy(d, fakeflash + 4096, n); return 0; }
void plat_set_palette(int i, int inv) { (void)i; (void)inv; }
void plat_set_leds_level(int l) { (void)l; }
void plat_set_usb_only(int m) { (void)m; }
void plat_set_screen_safe(int s) { (void)s; }
int plat_bta_avail(void) { return 1; }
int plat_bta_on(void) { return 1; }
void plat_bta_power(int on) { (void)on; }
void plat_bta_scan(void) {}
int plat_bta_rows(void) { return 2; }
int plat_bta_row(int r, char *name) { strcpy(name, r ? "JBL Go 3" : "WH-1000XM4"); return r ? 2 : 1; }
int plat_bta_connect(int r) { (void)r; return 0; }
void plat_bta_hangup(void) {}
int plat_bta_forget(int r) { (void)r; return 0; }
int plat_bta_state(void) { return 7; }
const char *plat_bta_status(void) { return "playing"; }

static void shot(const char *fn)
{
    FILE *f = fopen(fn, "wb"); int x, y;
    fprintf(f, "P6 %d %d 255\n", GW, GH);
    for (y = 0; y < GH; y++) for (x = 0; x < GW; x++) {
        int on = (g_fb[y * GSTRIDE + x / 8] >> (7 - x % 8)) & 1, on2 = (g_fb2[y * GSTRIDE + x / 8] >> (7 - x % 8)) & 1;
        unsigned short v = g_color_on ? g_band_pal[y / 8][on | on2 << 1] : (on ? 0 : 0xFE20);
        unsigned char c[3] = {(unsigned char)((v >> 11) << 3), (unsigned char)(((v >> 5) & 63) << 2), (unsigned char)((v & 31) << 3)};
        fwrite(c, 1, 3, f);
    }
    fclose(f);
}

static short wav[44118 * 60 * 2]; static int wn;
static void wav_write(const char *fn)
{
    FILE *f = fopen(fn, "wb"); int bytes = wn * 4, sr = 44118, br = sr * 4, t;
    fwrite("RIFF", 1, 4, f); t = 36 + bytes; fwrite(&t, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    t = 16; fwrite(&t, 4, 1, f); short s = 1; fwrite(&s, 2, 1, f); s = 2; fwrite(&s, 2, 1, f);
    fwrite(&sr, 4, 1, f); fwrite(&br, 4, 1, f); s = 4; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f); fwrite(wav, 2, (size_t)wn * 2, f); fclose(f);
}

static pl_input_t in; static uint32_t ms; static int feed_tone; static double tph;
static void run(int msec)
{
    int b;
    for (b = 0; b < msec * 441 / 1280 + 1; b++) {
        float l[128], r[128], il[128], ir[128]; int i;
        for (i = 0; i < 128; i++) {
            float v = 0;
            if (feed_tone) { tph += (feed_tone == 1 ? 330.0 : 110.0) / 44117.6; v = 0.5f * (float)sin(tph * 6.2831853) * (float)sin(tph * 0.01); }
            il[i] = ir[i] = v;
        }
        nu_app_input(il, ir, 128);
        pl_app_audio(l, r, 128);
        for (i = 0; i < 128 && wn < 44118 * 60; i++) { wav[2 * wn] = (short)(l[i] * 32000); wav[2 * wn + 1] = (short)(r[i] * 32000); wn++; }
        if (b % 6 == 0) { ms += 17; pl_app_frame(&in, ms); memset(in.enc, 0, sizeof in.enc); in.buttons &= 0; }
    }
}
static void press(int bt) { in.buttons = 1u << bt; pl_app_frame(&in, ms += 17); in.buttons = 0; pl_app_frame(&in, ms += 17); }

int main(void)
{
    in.master = 800;
    pl_app_init(44117.647f, 0);
    run(3000); shot("cloud.ppm");
    in.enc[E_K2] = 10; run(20); in.enc[E_SELECT] = 1; run(500); shot("cloud2.ppm");
    in.buttons = 1u << B_EDIT; pl_app_frame(&in, ms += 17); shot("cloud_edit.ppm"); in.buttons = 0;
    press(B_REC); run(100); shot("catch.ppm");
    press(B_REC); run(300); shot("armed.ppm");
    feed_tone = 1; run(2500); shot("rec.ppm");
    feed_tone = 0; press(B_REC); run(200);
    run(4000); shot("cloud_caught.ppm");
    press(B_GLO); run(100); shot("bt.ppm");
    press(B_GLO); press(B_HOME); in.enc[E_K4] = 5; run(50); press(B_SAVE); run(300);
    { uint32_t l0 = SND.len; int p0 = NP.st[0].pitch; pl_app_init(44117.647f, ms); run(200); printf("reload len %u (was %u) pitch %d (was %d)\n", SND.len, l0, NP.st[0].pitch, p0); }
    /* VISION: a strip of frames for each mode and colour (vis_<m><c>_<n>.ppm), and a film (film_<n>.ppm) */
    {
        extern void nu_vision_knob(int k, int d); extern void nu_vision_mode(int d); extern void nu_vision_color(int d);
        char fn[64]; int m, f, k;
        NP.st[0].on = NP.st[1].on = NP.st[2].on = 1; NP.st[3].on = 1;
        NP.st[0].dens = 0.75f; NP.st[1].dens = 0.6f; NP.st[1].pitch = 7; NP.st[2].pitch = -12; NP.st[2].scan = 0.3f; NP.st[3].pitch = 12; NP.st[3].scan = -0.4f;
        NP.st[0].scan = 0.15f; NP.st[1].drift = 1.0f; NP.st[0].spray = 0.15f; NP.st[1].pan = 1.0f;
        press(B_REC); press(B_HOME); press(B_HOME);   /* the catch, the cloud, VISION */
        for (k = 0; k < 4; k++) NP.st[k].level = 0.8f;
        ms += 3000; run(60);
        static const int MODE_COL[4][2] = {{0, 0}, {1, 1}, {2, 2}, {3, 3}};
        for (m = 0; m < 4; m++) {
            if (m) nu_vision_mode(1);
            if (m) nu_vision_color(1);
            if (m == 1) { nu_vision_knob(2, 20); nu_vision_knob(1, 10); nu_vision_knob(0, 25); }   /* ORBIT: turning, a tunnel */
            if (m == 2) { nu_vision_knob(2, -20); nu_vision_knob(1, -10); nu_vision_knob(0, 15); }
            if (m == 3) { nu_vision_knob(0, -40); }
            for (f = 0; f < 90; f++) { run(17); if (f % 15 == 14) { sprintf(fn, "vis_%d_%d.ppm", m, f / 15); ms += 3000; shot(fn); } }
            (void)MODE_COL; (void)k;
        }
        nu_vision_color(1); nu_vision_mode(1);   /* ASH, CLOUD */
        for (f = 0; f < 240; f++) { run(17); ms += 2000; sprintf(fn, "film_%03d.ppm", f);
            if (f == 80) nu_vision_mode(1); if (f == 80) nu_vision_color(-4); if (f == 160) nu_vision_mode(2);
            if (f == 160) nu_vision_color(2); shot(fn); }
        in.buttons = 1u << B_EDIT; in.enc[E_K2] = 3; pl_app_frame(&in, ms += 17); shot("vis_overlay.ppm"); in.buttons = 0;
    }
    wav_write("nuage.wav");
    printf("len %u rate %u gain %.2f\n", SND.len, SND.rate, SND.gain);
    return 0;
}
