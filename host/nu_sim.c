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
int plat_bta_connect_upd(int r) { (void)r; return 0; }
void plat_upd_enter(void) {}
int plat_battery(void) { return 34; }
int plat_battery_raw(void) { return 560; }
int plat_bta_log(int i, char *out, int cap) { if (i > 2) return 0; snprintf(out, cap, "L2CAP channel open 0x0003 0x00%d", 40 + i); return 1; }
int plat_usb_power(void) { return 0; }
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
static int nan_seen;
static void stats(const char *what)
{
    double e = 0; int i, pk = 0;
    for (i = 0; i < wn * 2; i++) { int a = abs(wav[i]); e += (double)wav[i] * wav[i]; if (a > pk) pk = a; }
    printf("%-22s rms %5.3f peak %5.3f grains %d load-free%s\n", what, wn ? sqrt(e / (wn * 2)) / 32000.0 : 0, pk / 32000.0, nu_grains_active(), nan_seen ? "  NAN!" : "");
}
static void wav_part(const char *fn, const char *what) { wav_write(fn); stats(what); wn = 0; }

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
        for (i = 0; i < 128; i++) if (l[i] != l[i] || r[i] != r[i]) nan_seen = 1;
        for (i = 0; i < 128 && wn < 44118 * 60; i++) { wav[2 * wn] = (short)(l[i] * 32000); wav[2 * wn + 1] = (short)(r[i] * 32000); wn++; }
        if (b % 6 == 0) { ms += 17; pl_app_frame(&in, ms); memset(in.enc, 0, sizeof in.enc); }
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
    run(4000); shot("cloud_caught.ppm"); printf("after the catch: det %.2f tune %.2f\n", NP.det_note, NP.tune);
    press(B_GLO); run(100); shot("fx.ppm");
    press(B_GLO); run(100); shot("bt.ppm");
    press(B_GLO); press(B_HOME); in.enc[E_K4] = 5; run(50); press(B_SAVE); run(300);
    { uint32_t l0 = SND.len; int p0 = NP.st[1].pitch; pl_app_init(44117.647f, ms); run(200); printf("reload len %u (was %u) pitch %d (was %d)\n", SND.len, l0, NP.st[1].pitch, p0); }
    /* a save from 0.1: its settings stop at the freeze */
    {
        uint32_t old = (uint32_t)(uintptr_t)&((nu_params_t *)0)->filter, l0 = SND.len;
        memcpy(fakeflash + 24, &old, 4);
        memset(fakeflash + 28 + old, 0xFF, sizeof(nu_params_t) - old);
        NP.st[2].pitch = 5;
        pl_app_init(44117.647f, ms); run(100);
        printf("0.1 save: len %u (was %u) np %u, filter %.2f bpm %.0f keys %d st1 pitch %d\n", SND.len, l0, old, NP.filter, NP.bpm, NP.keys, NP.st[1].pitch);
    }
    wn = 0; nan_seen = 0;
    NP.st[0].level = NP.st[1].level = 0.8f; NP.st[2].level = NP.st[3].level = 0.0f;
    run(3000); wav_part("t_base.wav", "base");
    /* the filter: low-pass, resonant, an LFO sweeping it */
    NP.filter = -0.5f; NP.reso = 0.75f; NP.lfo[0].dest = LD_FILTER; NP.lfo[0].depth = 0.5f; NP.lfo[0].rate = 0.45f; NP.lfo[0].shape = NLS_SINE;
    run(4000); press(B_LFO); run(500); shot("lfo.ppm"); wav_part("t_filter.wav", "filter lfo");
    NP.lfo[0].dest = LD_OFF; press(B_GLO); run(300); shot("fx_lp.ppm");
    NP.filter = 0.6f; run(2000); shot("fx_hp.ppm"); wav_part("t_hp.wav", "high-pass"); press(B_HOME);
    NP.filter = 0.0f; NP.reso = 0.2f;
    /* the beat: stream 1 on 1/16, a 1/8D ping-pong */
    press(B_HOME); press(B_SEQ); in.enc[E_K3] = 3; run(50);
    NP.dtime = 12.0f / 13.0f; NP.dfb = 0.6f; NP.dmix = 0.6f; NP.bpm = 100.0f;
    run(4000); press(B_GLO); run(300); shot("fx2.ppm"); in.buttons = 1u << B_EDIT; pl_app_frame(&in, ms += 17); shot("fx_edit.ppm"); in.buttons = 0;
    press(B_HOME); run(50); shot("cloud_sync.ppm"); wav_part("t_sync_delay.wav", "sync + delay");
    NP.dtime = 0.0f; NP.dfb = 0.9f; run(1500); wav_part("t_comb.wav", "5 ms comb, fb 90");
    NP.dmix = 0.0f; NP.sync[0] = 0;
    /* POLY: C E G held, then let go */
    NP.keys = K_POLY; NP.attack = 0.5f; NP.release = 0.6f;
    in.keys = (1u << 7); run(300); in.keys |= 1u << 11; run(300); in.keys |= 1u << 14; run(1500);
    press(B_ENV); run(100); shot("keys.ppm");
    in.keys = 0; run(2500); shot("keys_off.ppm"); wav_part("t_poly.wav", "poly C E G, release");
    /* MIDI notes in, a MIDI clock at 90 */
    nu_app_note(0x90, 57, 100); run(800);
    { int i; uint32_t t0 = nu_engine_now(); nu_clock_in(0xFA, t0);
      for (i = 1; i < 200; i++) { uint32_t at = t0 + (uint32_t)(i * 44117.647 * 60.0 / 90.0 / 24.0); while (nu_engine_now() < at) run(1); nu_clock_in(0xF8, at); } }
    printf("clock: ext %d bpm %.1f beat %.2f (want ~%.2f)\n", nu_clock_ext(), nu_clock_bpm(), nu_clock_beat(), 199.0 / 24.0);
    nu_app_note(0x80, 57, 0); run(1500); wav_part("t_midi.wav", "midi note A3");
    printf("nan %d\n", nan_seen);
    /* the scale: the caught 330 Hz (E4 +2c) found, tuned onto C; A minor, scattered */
    { float m = 0; int f = nu_detect(&m); printf("detect: %d %.2f (E4 = 64.02)  det_note %.2f tune %.2f\n", f, m, NP.det_note, NP.tune); }
    NP.keys = K_TRANSPOSE; NP.scale = 2; NP.key = 9; NP.scatter = 0.6f; NP.st[0].dens = 0.8f; NP.st[1].dens = 0.8f;
    press(B_HOME); press(B_SCL); run(2000); shot("scale.ppm");
    { uint8_t c[12]; int i; nu_pc_counts(c); printf("grains by note:"); for (i = 0; i < 12; i++) printf(" %d", c[i]); printf("  (A minor: C D E F G A B)\n"); }
    wav_part("t_scale.wav", "A minor scatter");
    in.buttons = 1u << B_EDIT; pl_app_frame(&in, ms += 17); shot("scale_edit.ppm"); in.buttons = 0;
    /* the performance effects, one by one (white keys with FX held), then a latched pair */
    {
        static const int WK[16] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26};
        char nm[32]; int e;
        NP.scale = 0; NP.scatter = 0;
        press(B_FX);
        for (e = 0; e < 12; e++) {
            in.keys = 1u << WK[e]; run(700);
            if (e == 3) shot("perform.ppm");
            in.keys = 0; run(400);
            sprintf(nm, "fx %d", e); wav_part("t_fx.wav", nm);
        }
        in.keys = 1u << WK[1]; run(100); in.keys = 0; run(50); in.keys = 1u << WK[10]; run(100); in.enc[E_K2] = 5; run(50); in.keys = 0; run(50);
        shot("perform_latched.ppm"); press(B_FX); run(1500);
        printf("latched pfx %x freeze %d\n", nu_pfx, NP.freeze);
        wav_part("t_fx_latched.wav", "repeat+throw latched");
    }
    /* 0.7: an effect on the selected stream only: SELECT on PERFORM picks it (1..4, then all) */
    {
        static const int WK[16] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26};
        int k;
        in.buttons = 1u << B_EDIT; pl_app_frame(&in, ms += 17); in.buttons |= 1u << B_FX; pl_app_frame(&in, ms += 17); in.buttons = 0; pl_app_frame(&in, ms += 17);
        printf("all off: pfx %x\n", nu_pfx);
        for (k = 0; k < 4; k++) NP.st[k].on = 1, NP.st[k].level = 0.8f, NP.st[k].dens = 0.6f;
        press(B_FX);                                            /* PERFORM */
        in.enc[E_SELECT] = 1; pl_app_frame(&in, ms += 17); in.enc[E_SELECT] = 0;   /* stream 2 */
        in.keys = 1u << WK[8]; run(100); in.keys = 0; run(50);  /* CRUSH, latched, on stream 2 */
        NP.pfp[PF_CRUSH][0] = 1.0f; NP.pfp[PF_CRUSH][1] = 1.0f; NP.pfp[PF_CRUSH][3] = 1.0f;
        printf("crush on stream 2: pfx %x tgt %x\n", nu_pfx, nu_pf_tgt[PF_CRUSH]);
        run(1500); shot("perform_stream.ppm"); wav_part("t_fx_stream.wav", "crush on stream 2");
        in.keys = 1u << WK[10]; run(100); in.keys = 0; run(50);  /* THROW on stream 2 */
        in.keys = 1u << WK[11]; run(100); in.keys = 0; run(50);  /* SPACE on stream 2 */
        in.keys = 1u << WK[9]; run(100); in.keys = 0; run(50);   /* GATE on stream 2 */
        in.keys = 1u << WK[1]; run(100); in.keys = 0; run(50);   /* REPEAT on stream 2 */
        run(1500); wav_part("t_fx_stream.wav", "four on stream 2");
        for (k = 0; k < 3; k++) { in.enc[E_SELECT] = 1; pl_app_frame(&in, ms += 17); } in.enc[E_SELECT] = 0;   /* all */
        in.keys = 1u << WK[8]; run(100); in.keys = 0; run(50);  /* CRUSH: moved to all */
        printf("crush moved: pfx %x tgt %x\n", nu_pfx, nu_pf_tgt[PF_CRUSH]);
        run(1500); shot("perform_all.ppm"); wav_part("t_fx_stream.wav", "crush on all");
        printf("nan %d\n", nan_seen);
    }
    /* 0.7: an LFO on an effect's knob (THROW's time), seen on the LFO page */
    {
        int i;
        press(B_FX);                                            /* (PERFORM off) */
        press(B_LFO);
        for (i = 0; i < LD_FX; i++) { in.enc[E_K4] = 1; pl_app_frame(&in, ms += 17); } in.enc[E_K4] = 0;
        NP.lfo[0].depth = 0.8f; NP.lfo[0].rate = 0.5f;
        printf("lfo 1: dest %d target %d (THROW TIME = %d)\n", NP.lfo[0].dest, NP.lfo[0].target, PF_THROW * 4);
        run(2000); shot("lfo_fx.ppm"); wav_part("t_lfo_fx.wav", "LFO on THROW time");
        in.buttons = 1u << B_EDIT; in.enc[E_K4] = 1; pl_app_frame(&in, ms += 17); in.enc[E_K4] = 0; pl_app_frame(&in, ms += 17);
        shot("lfo_fx_edit.ppm"); in.buttons = 0;
        printf("lfo 1: target %d  nan %d\n", NP.lfo[0].target, nan_seen);
    }
    return 0;
}
