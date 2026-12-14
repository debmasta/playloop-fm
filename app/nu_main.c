/* SPDX-License-Identifier: GPL-3.0-only
 * NUAGE FM-1: the main loop's side. Three pages: CLOUD (the four streams on the sound), CATCH (a sound from the
 * cable), BLUETOOTH (headphones, a speaker).
 *
 *   CLOUD     K1..K4   the selected stream: POS SIZE DENSITY PITCH (EDIT held: SPRAY SCAN WIDTH LEVEL)
 *             SELECT   which stream (1..4)          ALGO  the room        PRESETS  the grains' shape
 *             PLAY     the cloud on / off           SCL   the stream on / off
 *             FX       freeze (held, or tapped: latched)                ENV   backwards: never, half, always
 *             LFO      the stream wanders: off, a little, a lot         SEQ   a dice on the stream
 *             ARP      keys gate the cloud (else they only transpose it) OCT-/OCT+  the keyboard's octave
 *             keys     the cloud's pitch, while held (C4: as caught)
 *   CATCH     REC      arm: the next sound from the cable is caught; REC again: stop
 *             K1       LO (long, 8 bit 32 kHz) or HI (short, 16 bit 44.1 kHz)     K2  hear the cable (monitor)
 *   VISION    the cloud as light (nu_vision.c); every control plays the cloud as on CLOUD, but EDIT held:
 *             K1..K4 TRAIL ZOOM TURN GLOW, ALGO the picture's mode, PRESETS its colours
 *   BLUETOOTH SELECT the row, EDIT connect, FX power, SCL scan, SEQ hang up, ARP forget
 *   HOME the cloud (on the cloud: VISION, and back), REC the catch, GLO Bluetooth */
#include "nu.h"
#include "pl_app.h"
#include "pl_ui.h"
#include "pl_gfx.h"
#include "pl_port.h"
#include "pl_platform.h"

uint8_t pl_leds[NLEDS];

enum { P_CLOUD, P_CATCH, P_BT, P_VISION };
static int page = P_CLOUD, sel, cap_q = Q_LO, edit2, bt_row, oct;
static uint32_t prev_buttons, prev_keys, now, toast_until, fx_down_at;
static char toast_s[40];
static int freeze_latched;
static float knob_flash[4];
static int last_knob = -1;
static uint32_t last_knob_at, touched_at;

void toast(const char *s) { pl_strncpy(toast_s, s, sizeof toast_s); toast_until = now + 1400u; }

/* ---------------------------------------------------------------- entry points */
/* the save: a header (the sound's form, a checksum, the settings), then the sound */
#define NU_MAGIC 0x3155414Eu              /* "NAU1" */
typedef struct {
    uint32_t magic, len, rate, q, sum, gain_bits, np_size;
    nu_params_t np;
} nu_save_t;
static nu_save_t SV;
static int save_pending;

static uint32_t snd_bytes(void) { return SND.len * (SND.q == Q_HI ? 2u : 1u); }
static uint32_t sum_of(const uint8_t *p, uint32_t n) { uint32_t s = 0x9E3779B9u, i; for (i = 0; i < n; i++) s = (s << 5) + s + p[i]; return s; }

static void do_save(void)
{
    uint32_t n = snd_bytes();
    union { float f; uint32_t u; } g;
    uint8_t run = NP.running;
    int rc;
    if (SND.len < 2u) { toast("nothing to save"); return; }
    NP.running = 0;
    pl_memset(&SV, 0, sizeof SV);
    SV.magic = NU_MAGIC; SV.len = SND.len; SV.rate = SND.rate; SV.q = SND.q;
    SV.sum = sum_of(nu_buf(), n);
    g.f = SND.gain; SV.gain_bits = g.u;
    SV.np_size = sizeof(nu_params_t); SV.np = NP; SV.np.running = run;
    rc = plat_snd_save(&SV, sizeof SV, nu_buf(), n);
    NP.running = run;
    toast(rc ? "save failed" : "saved");
}

static int do_load(void)
{
    union { float f; uint32_t u; } g;
    uint32_t n;
    if (plat_snd_load(&SV, sizeof SV, 0, 0) || SV.magic != NU_MAGIC || SV.np_size != sizeof(nu_params_t) ||
        SV.len < 2u || (SV.rate != 32000u && SV.rate != 44100u)) return 0;
    n = SV.len * (SV.q == Q_HI ? 2u : 1u);
    if (n > NU_BYTES) return 0;
    if (plat_snd_load(&SV, sizeof SV, nu_buf(), n) || sum_of(nu_buf(), n) != SV.sum) return 0;
    SND.len = 0;
    SND.q = (uint8_t)SV.q; SND.rate = SV.rate;
    g.u = SV.gain_bits; SND.gain = g.f;
    NP = SV.np;
    NP.keys_down = 0; NP.transpose = 0;
    SND.len = SV.len;
    nu_wave_dirty = 1;
    return 1;
}

void pl_app_init(float sample_rate, uint32_t ms)
{
    nu_engine_init(sample_rate);
    if (!do_load()) nu_demo_sound();
    now = ms;
    plat_set_palette(1, 0);              /* AMBER: black on amber */
    plat_set_leds_level(1);
    plat_set_usb_only(0);
    plat_set_screen_safe(0);
}

void pl_app_audio(float *left, float *right, int n) { nu_engine_render(left, right, n); }

/* the platform's: the cable's sound this block, before the render */
void nu_app_input(const float *l, const float *r, int n) { nu_engine_input(l, r, n); }

/* ---------------------------------------------------------------- controls */
static int pressed(const pl_input_t *in, int b) { return (in->buttons & (1u << b)) && !(prev_buttons & (1u << b)); }
static int held(const pl_input_t *in, int b) { return (in->buttons & (1u << b)) != 0; }

static float stepf(float v, int d, float per) { return pl_clampf(v + (float)d * per, 0.0f, 1.0f); }

static void dice(nu_stream_t *s)
{
    static pl_rng_t r = {0x1234567u};
    s->pos = pl_rng_unit(&r);
    s->spray = pl_rng_unit(&r) * 0.4f;
    s->size = 0.2f + pl_rng_unit(&r) * 0.6f;
    s->dens = 0.2f + pl_rng_unit(&r) * 0.6f;
    s->pitch = (int)((pl_rng_unit(&r) * 5.0f)) * 12 / 2 - 12;   /* -12 -6 0 6 12 */
    s->scan = (pl_rng_unit(&r) - 0.5f) * 0.8f;
    s->pan = pl_rng_unit(&r);
}

static void knob(int k, int d)
{
    nu_stream_t *s = &NP.st[sel];
    last_knob = k; last_knob_at = now;
    if (page == P_CATCH) {
        if (k == 0 && d) { cap_q = d > 0 ? Q_HI : Q_LO; }
        if (k == 1) NP.monitor = stepf(NP.monitor, d, 0.05f);
        return;
    }
    if (page == P_VISION && edit2) { nu_vision_knob(k, d); return; }
    if (page != P_CLOUD && page != P_VISION) return;
    if (!edit2) {
        if (k == 0) s->pos = pl_wrap01(s->pos + (float)d * 0.004f);
        if (k == 1) s->size = stepf(s->size, d, 0.01f);
        if (k == 2) s->dens = stepf(s->dens, d, 0.01f);
        if (k == 3) s->pitch = pl_clampi(s->pitch + d, -24, 24);
    } else {
        if (k == 0) s->spray = stepf(s->spray, d, 0.01f);
        if (k == 1) s->scan = pl_clampf(s->scan + (float)d * 0.02f, -1.0f, 1.0f);
        if (k == 2) s->pan = stepf(s->pan, d, 0.02f);
        if (k == 3) s->level = stepf(s->level, d, 0.02f);
    }
}

static void bt_controls(const pl_input_t *in)
{
    int rows = plat_bta_rows();
    if (in->enc[E_SELECT]) bt_row = pl_clampi(bt_row + in->enc[E_SELECT], 0, rows > 0 ? rows - 1 : 0);
    if (pressed(in, B_FX)) plat_bta_power(!plat_bta_on());
    if (pressed(in, B_SCL)) { if (!plat_bta_on()) plat_bta_power(1); plat_bta_scan(); }
    if (pressed(in, B_EDIT)) { if (plat_bta_connect(bt_row) < 0) toast("nothing on that row"); }
    if (pressed(in, B_SEQ)) plat_bta_hangup();
    if (pressed(in, B_ARP)) { if (plat_bta_forget(bt_row) == 0) toast("forgotten"); }
}

static void controls(const pl_input_t *in)
{
    int k, i;
    uint32_t keys = in->keys;
    if (in->buttons & ~prev_buttons) touched_at = now;
    for (k = 0; k < NENC; k++) if (in->enc[k]) touched_at = now;
    if (pressed(in, B_HOME)) page = page == P_CLOUD ? P_VISION : P_CLOUD;
    if (pressed(in, B_GLO)) page = page == P_BT ? P_CLOUD : P_BT;
    if (pressed(in, B_REC)) {
        if (page != P_CATCH) { page = P_CATCH; }
        else if (nu_capture_state() == CAP_IDLE) nu_capture_arm(cap_q);
        else nu_capture_stop();
    }
    if (page == P_BT) { bt_controls(in); return; }

    edit2 = held(in, B_EDIT);
    for (k = 0; k < 4; k++) if (in->enc[E_K1 + k]) knob(k, in->enc[E_K1 + k]);
    if (page == P_CATCH) {
        if (pressed(in, B_PLAY)) NP.running = !NP.running;
        return;
    }
    if (in->enc[E_SELECT]) sel = (sel + in->enc[E_SELECT] % 4 + 8) & 3;
    if (page == P_VISION && edit2) {
        if (in->enc[E_ALGO]) nu_vision_mode(in->enc[E_ALGO] > 0 ? 1 : -1);
        if (in->enc[E_PRESETS]) nu_vision_color(in->enc[E_PRESETS] > 0 ? 1 : -1);
    }
    else if (in->enc[E_ALGO]) NP.room = stepf(NP.room, in->enc[E_ALGO], 0.02f);
    else if (in->enc[E_PRESETS]) NP.shape = stepf(NP.shape, in->enc[E_PRESETS], 0.05f);
    if (pressed(in, B_PLAY)) NP.running = !NP.running;
    if (pressed(in, B_SCL)) NP.st[sel].on = !NP.st[sel].on;
    if (pressed(in, B_ENV)) {
        float r = NP.st[sel].rev;
        NP.st[sel].rev = r < 0.25f ? 0.5f : r < 0.75f ? 1.0f : 0.0f;
        toast(NP.st[sel].rev == 0.0f ? "forwards" : NP.st[sel].rev < 0.75f ? "half backwards" : "backwards");
    }
    if (pressed(in, B_LFO)) {
        float d = NP.st[sel].drift;
        NP.st[sel].drift = d < 0.1f ? 0.3f : d < 0.6f ? 1.0f : 0.0f;
        toast(NP.st[sel].drift == 0.0f ? "still" : NP.st[sel].drift < 0.6f ? "wanders a little" : "wanders a lot");
    }
    if (pressed(in, B_SEQ)) { dice(&NP.st[sel]); toast("dice"); }
    if (pressed(in, B_SAVE)) { save_pending = 3; toast("saving..."); }
    if (pressed(in, B_ARP)) { NP.gate = !NP.gate; toast(NP.gate ? "keys play the cloud" : "keys transpose it"); }
    if (pressed(in, B_OCTDN)) oct = pl_clampi(oct - 1, -2, 2);
    if (pressed(in, B_OCTUP)) oct = pl_clampi(oct + 1, -2, 2);
    if (pressed(in, B_FX)) { fx_down_at = now; NP.freeze = 1; }
    if (!held(in, B_FX) && (prev_buttons & (1u << B_FX))) {   /* a tap latches, a hold is momentary */
        if (now - fx_down_at < 250u) freeze_latched = !freeze_latched;
        NP.freeze = (uint8_t)freeze_latched;
    }
    /* keys: the highest held sets the pitch (C4, key 7: as caught) */
    NP.keys_down = keys != 0;
    if (keys) {
        int top = 0;
        for (i = 0; i < NKEYS; i++) if (keys & (1u << i)) top = i;
        if ((keys & ~prev_keys) || !(prev_keys)) NP.transpose = top - 7 + 12 * oct;
    } else if (!NP.gate) NP.transpose = 0;
    prev_keys = keys;
}

/* ---------------------------------------------------------------- the screen */

#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
/* the screen's zones (8-row bands): plane bits 00 paper, 01 ink, 10 the overlay, 11 ink over it */
enum { Z_TOP_END = 2, Z_WAVE_END = 14, Z_LANE_END = 19 };   /* bands 0-1 the bar, 2-13 the sound, 14-18 the lanes, 19-29 below */
#define Y_WAVE 16
#define H_WAVE 96
#define Y_LANE 112
#define Y_LOW 152
static void zones(void)
{
    int b;
    for (b = 0; b < GH / 8; b++) {
        uint16_t *p = g_band_pal[b];
        if (b < Z_TOP_END) { p[0] = RGB(248, 232, 238); p[1] = RGB(24, 18, 22); p[2] = RGB(90, 80, 96); p[3] = RGB(24, 18, 22); }
        else if (b < Z_WAVE_END) { p[0] = RGB(247, 214, 224); p[1] = RGB(27, 20, 23); p[2] = RGB(200, 196, 218); p[3] = RGB(27, 20, 23); }
        else if (b < Z_LANE_END) { p[0] = RGB(240, 200, 214); p[1] = RGB(58, 37, 48); p[2] = RGB(200, 196, 218); p[3] = RGB(58, 37, 48); }
        else { p[0] = RGB(211, 230, 243); p[1] = RGB(27, 36, 48); p[2] = RGB(242, 184, 203); p[3] = RGB(27, 36, 48); }
    }
    g_color_on = 1;
}
static void overlay(int x, int y, int w, int h)      /* the translucent grey-blue (plane 2) */
{
    g_plane(1);
    if (w > 0) g_fill(x, y, w, h, C_INK);
    g_plane(0);
}

/* a 0..1 bar: its frame in ink, its fill in the zone's accent (plane 2) */
static void bar(int x, int y, int w, float v)
{
    g_rect(x, y, w, 6, C_INK);
    overlay(x + 1, y + 1, (int)((float)(w - 2) * pl_clampf(v, 0.0f, 1.0f)), 4);
}

static void top_line(const char *title)
{
    char b[24];
    g_fill(0, 0, GW, 16, C_INK);
    g_caps(title, 6, 2, 2, C_PAPER);
#ifdef PL_FM1
    {   /* the test's canary (fm1_main.c): a write under the noinit, where it landed and what */
        extern volatile uint32_t nu_can_n, nu_can_addr, nu_can_val;
        if (nu_can_n) {
            static const char H[] = "0123456789ABCDEF";
            char c[24];
            int i;
            uint32_t a = nu_can_addr & 0xFFFFu, v = nu_can_val;
            c[0] = 'C'; c[1] = ' ';
            for (i = 0; i < 4; i++) c[2 + i] = H[(a >> (12 - 4 * i)) & 15u];
            c[6] = ' ';
            for (i = 0; i < 8; i++) c[7 + i] = H[(v >> (28 - 4 * i)) & 15u];
            c[15] = 0;
            g_fill(0, 0, GW, 16, C_INK);
            g_caps(c, 6, 2, 2, C_PAPER);
            return;
        }
    }
#endif
    {
        int st = plat_bta_state();
        const char *bt = st >= 5 ? "BT" : st > 0 ? "bt" : "";
        g_text_r(bt, GW - 6, 2, C_PAPER);
    }
    g_fmt(b, sizeof b, "%d%%", (int)(nu_engine_load() * 100.0f));
    g_text_r(b, GW - 28, 2, C_PAPER);
}

static void draw_wave(int x0, int y0, int h)
{
    int c, mid = y0 + h / 2;
    if (SND.len < 2u) { g_text_c("no sound yet: REC", GW / 2, mid - 6, C_INK); return; }
    for (c = 0; c < NU_WAVE_W; c++) {
        int a = mid - ((int)nu_wave_hi[c] - 128) * (h / 2) / 128, b = mid - ((int)nu_wave_lo[c] - 128) * (h / 2) / 128;
        if (b < a) { int t = a; a = b; b = t; }
        g_fill(x0 + c, a, 1, b - a + 1, C_INK);
    }
}

static float grain_frac(const nu_stream_t *p)        /* a grain's length, as a part of the sound */
{
    float dur = 0.008f * pl_powf(125.0f, p->size), sp = (float)SND.rate * pl_exp2f((float)p->pitch / 12.0f);
    return SND.len > 1u ? dur * sp / (float)SND.len : 0.0f;
}

static void draw_cloud(void)
{
    static const char *const NAMES1[4] = {"POS", "SIZE", "DENS", "PITCH"}, *const NAMES2[4] = {"SPRAY", "SCAN", "WIDTH", "LEVEL"};
    const int wx = 4;
    int s, i, n;
    float gp[NU_GRAINS];
    uint8_t gs[NU_GRAINS];
    char b[24];
    nu_stream_t *cur = &NP.st[sel];
    top_line(NP.freeze ? "NUAGE  FROZEN" : NP.running ? "NUAGE" : "NUAGE  STOPPED");
    /* the selected stream's reach over the sound: from its spray's start to its last grain's end, translucent */
    if (SND.len > 1u && cur->on && cur->level > 0.0f) {
        float h = nu_stream_head(sel), lo = h - cur->spray * 0.5f, w = cur->spray + grain_frac(cur);
        int x0 = wx + (int)(lo * (float)NU_WAVE_W), ww = (int)(w * (float)NU_WAVE_W) + 1;
        if (ww > NU_WAVE_W) ww = NU_WAVE_W;
        if (x0 < wx) { overlay(wx + NU_WAVE_W - (wx - x0), Y_WAVE + 2, wx - x0, H_WAVE - 4); ww -= wx - x0; x0 = wx; }
        if (x0 + ww > wx + NU_WAVE_W) { overlay(wx, Y_WAVE + 2, x0 + ww - (wx + NU_WAVE_W), H_WAVE - 4); ww = wx + NU_WAVE_W - x0; }
        overlay(x0, Y_WAVE + 2, ww, H_WAVE - 4);
    }
    draw_wave(wx, Y_WAVE + 4, H_WAVE - 8);
    /* the live grains: black dots on the sound, a row per stream */
    n = nu_grain_dots(gp, gs, NU_GRAINS);
    for (i = 0; i < n; i++) {
        int x = wx + (int)(gp[i] * (float)NU_WAVE_W), y = Y_WAVE + 10 + gs[i] * 24;
        g_disc(x, y, 2, C_INK);
    }
    /* the lanes, in the pink: each stream's spray around its head */
    for (s = 0; s < NU_STREAMS; s++) {
        const nu_stream_t *p = &NP.st[s];
        int y = Y_LANE + 4 + s * 9, hx = wx + (int)(nu_stream_head(s) * (float)NU_WAVE_W);
        int sw = (int)(p->spray * (float)NU_WAVE_W);
        if (s == sel) g_fill(0, y - 1, 3, 8, C_INK);
        g_rect(wx, y, NU_WAVE_W, 7, C_INK);
        if (!p->on || p->level <= 0.0f) { g_dither(wx + 1, y + 1, NU_WAVE_W - 2, 5); continue; }
        if (sw > 0) overlay(pl_clampi(hx - sw / 2, wx + 1, wx + NU_WAVE_W - 2), y + 1, pl_mini(sw, NU_WAVE_W - 2), 5);
        g_fill(hx - 1, y - 1, 3, 9, C_INK);
    }
    /* below, in the blue: the selected stream */
    g_fmt(b, sizeof b, "STREAM %d%s", sel + 1, cur->on ? "" : "  OFF");
    g_caps(b, 6, Y_LOW + 4, 2, C_INK);
    g_fmt(b, sizeof b, "%s%s", cur->rev > 0.0f ? "<<  " : "", cur->drift > 0.0f ? "~" : "");
    g_text_r(b, GW - 6, Y_LOW + 6, C_INK);
    for (i = 0; i < 4; i++) {
        int x = 4 + i * 59;
        float v;
        const char *nm = edit2 ? NAMES2[i] : NAMES1[i];
        if (!edit2) v = i == 0 ? cur->pos : i == 1 ? cur->size : i == 2 ? cur->dens : ((float)cur->pitch + 24.0f) / 48.0f;
        else v = i == 0 ? cur->spray : i == 1 ? (cur->scan + 1.0f) * 0.5f : i == 2 ? cur->pan : cur->level;
        g_text(nm, x, Y_LOW + 26, C_INK);
        if (!edit2 && i == 3) g_fmt(b, sizeof b, "%+d", cur->pitch);
        else if (edit2 && i == 1) g_fmt(b, sizeof b, "%+d", (int)(cur->scan * 100.0f));
        else g_fmt(b, sizeof b, "%d", (int)(v * 100.0f + 0.5f));
        g_caps(b, x, Y_LOW + 40, 2, C_INK);
        bar(x, Y_LOW + 60, 54, v);
        if (last_knob == i && now - last_knob_at < 600u) g_rect(x - 2, Y_LOW + 23, 58, 46, C_INK);
    }
    g_fmt(b, sizeof b, "ROOM %d  SHAPE %d%s", (int)(NP.room * 100.0f), (int)(NP.shape * 100.0f), NP.gate ? "  GATE" : "");
    g_text(b, 4, Y_LOW + 74, C_INK);
}

static void draw_catch(void)
{
    char b[32];
    int st = nu_capture_state();
    float lv = nu_in_level(), mx = nu_capture_max_secs(cap_q);
    top_line("NUAGE  CATCH");
    g_caps(cap_q == Q_HI ? "HI" : "LO", 6, 28, 3, C_INK);
    g_fmt(b, sizeof b, cap_q == Q_HI ? "16 bit 44.1 kHz  %d.%d s" : "8 bit 32 kHz  %d.%d s",
          (int)mx, (int)(mx * 10.0f) % 10);
    g_text(b, 60, 36, C_INK);
    g_text("K1: LO / HI     K2: hear the cable", 6, 60, C_INK);
    /* the level */
    g_text("CABLE", 6, 84, C_INK);
    bar(60, 86, 170, lv);
    g_fill(60 + 2, 85, 1, 8, C_INK);
    if (st == CAP_IDLE) {
        g_caps("REC: CATCH", 6, 110, 2, C_INK);
        g_text("play a sound on the computer", 6, 136, C_INK);
        g_text("or the phone: its audio out", 6, 150, C_INK);
        g_text("to NUAGE over the USB cable", 6, 164 - 0, C_INK);
    } else if (st == CAP_ARMED) {
        g_fill(0, 106, GW, 26, C_INK);
        g_caps("WAITING...", 6, 110, 2, C_PAPER);
        g_text("it starts with the sound", 6, 140, C_INK);
    } else {
        float s = nu_capture_secs();
        g_fill(0, 106, GW, 26, C_INK);
        g_fmt(b, sizeof b, "REC %d.%d s", (int)s, (int)(s * 10.0f) % 10);
        g_caps(b, 6, 110, 2, C_PAPER);
        bar(6, 140, 228, s / mx);
        g_text("REC again: stop", 6, 152, C_INK);
    }
    draw_wave(4, 178, 42);
    g_fmt(b, sizeof b, "monitor %d   HOME: the cloud", (int)(NP.monitor * 100.0f));
    g_text(b, 6, 226, C_INK);
}

static void draw_bt(void)
{
    char name[18], b[32];
    int r, rows = plat_bta_rows();
    top_line("NUAGE  BLUETOOTH");
    if (!plat_bta_avail()) { g_text("no Bluetooth in this build", 6, 40, C_INK); return; }
    g_fmt(b, sizeof b, "%s  %s", plat_bta_on() ? "ON" : "OFF", plat_bta_status());
    g_caps(b, 6, 26, 2, C_INK);
    for (r = 0; r < rows && r < 8; r++) {
        int k = plat_bta_row(r, name), y = 56 + r * 18;
        if (!k) continue;
        if (r == bt_row) g_fill(0, y - 2, GW, 16, C_INK);
        g_fmt(b, sizeof b, "%s %s", k == 1 ? "*" : " ", name);
        g_text(b, 8, y, r == bt_row ? C_PAPER : C_INK);
    }
    if (!rows) g_text("SCL: look for headphones", 6, 60, C_INK);
    g_text("FX power  SCL scan  EDIT connect", 6, 206, C_INK);
    g_text("SEQ hang up  ARP forget  (* known)", 6, 220, C_INK);
}

/* VISION: the picture fills the screen; a touch brings the bar and the knobs' map up for a moment */
static void draw_vision(void)
{
    static const char *const NAMES1[4] = {"POS", "SIZE", "DENS", "PITCH"};
    char b[24], v[12];
    int i, b0;
    nu_stream_t *cur = &NP.st[sel];
    nu_vision_frame(!NP.freeze && NP.running);
    if (now - touched_at > 1800u && !edit2) return;
    for (b0 = 0; b0 < 2; b0++) { uint16_t *p = g_band_pal[b0]; p[0] = RGB(248, 232, 238); p[1] = RGB(24, 18, 22); p[2] = RGB(90, 80, 96); p[3] = RGB(24, 18, 22); }
    for (b0 = 25; b0 < 30; b0++) { uint16_t *p = g_band_pal[b0]; p[0] = RGB(24, 18, 22); p[1] = RGB(248, 232, 238); p[2] = RGB(200, 124, 154); p[3] = RGB(248, 232, 238); }
    g_plane(1); g_fill(0, 0, GW, 16, C_PAPER); g_fill(0, 200, GW, 40, C_PAPER); g_plane(0);
    g_fill(0, 200, GW, 40, C_PAPER);
    g_fmt(b, sizeof b, "%s  %s", nu_vision_mode_name(), nu_vision_color_name());
    top_line(NP.freeze ? "FROZEN" : edit2 ? b : "VISION");
    for (i = 0; i < 4; i++) {
        int x = 4 + i * 59;
        float f;
        const char *nm;
        if (edit2) { nm = nu_vision_names(i, v, sizeof v); }
        else {
            nm = NAMES1[i];
            f = i == 0 ? cur->pos : i == 1 ? cur->size : i == 2 ? cur->dens : 0.0f;
            if (i == 3) g_fmt(v, sizeof v, "%+d", cur->pitch); else g_fmt(v, sizeof v, "%d", (int)(f * 100.0f + 0.5f));
        }
        g_text(nm, x, 204, C_INK);
        g_caps(v, x, 222, 2, C_INK);
        if (last_knob == i && now - last_knob_at < 600u) { g_plane(1); g_fill(x - 2, 202, 56, 36, C_INK); g_plane(0); }
    }
}

static void leds(void)
{
    int i;
    pl_memset(pl_leds, 0, sizeof pl_leds);
    pl_leds[B_PLAY] = NP.running ? LED_ON : LED_GLOW;
    pl_leds[B_REC] = nu_capture_state() == CAP_REC ? LED_ON : nu_capture_state() == CAP_ARMED ? LED_BREATH : LED_GLOW;
    pl_leds[B_FX] = NP.freeze ? LED_ON : LED_GLOW;
    pl_leds[B_SCL] = NP.st[sel].on ? LED_ON : LED_GLOW;
    pl_leds[B_ENV] = NP.st[sel].rev > 0.0f ? LED_ON : LED_GLOW;
    pl_leds[B_LFO] = NP.st[sel].drift > 0.0f ? LED_ON : LED_GLOW;
    pl_leds[B_ARP] = NP.gate ? LED_ON : LED_GLOW;
    pl_leds[B_GLO] = page == P_BT ? LED_ON : LED_GLOW;
    pl_leds[B_HOME] = page == P_CLOUD ? LED_ON : page == P_VISION ? LED_BREATH : LED_GLOW;
    pl_leds[B_SEQ] = LED_GLOW;
    pl_leds[B_SAVE] = save_pending ? LED_ON : LED_GLOW;
    pl_leds[B_EDIT] = edit2 ? LED_ON : LED_GLOW;
    for (i = 0; i < NKEYS; i++) pl_leds[NBTN + i] = (prev_keys & (1u << i)) ? LED_ON : (i == 7 ? LED_MID : LED_OFF);
}

void pl_app_frame(const pl_input_t *in, uint32_t ms)
{
    now = ms;
    NP.master = (float)in->master / 1023.0f;
    controls(in);
    prev_buttons = in->buttons;
    if (nu_wave_dirty) {
        nu_wave_build();
        if (page == P_CATCH && SND.len > 256u && nu_capture_state() == CAP_IDLE) { page = P_CLOUD; toast("caught"); }
    }
    g_noclip();
    zones();
    g_plane(1); g_clear(C_PAPER); g_plane(0);
    g_clear(C_PAPER);
    if (page == P_VISION) draw_vision();
    else if (page == P_CLOUD) draw_cloud();
    else if (page == P_CATCH) draw_catch();
    else draw_bt();
    if (now < toast_until) {
        int w = g_text_w(toast_s) + 16;
        g_fill(GW / 2 - w / 2, 100, w, 22, C_INK);
        g_text_c(toast_s, GW / 2, 106, C_PAPER);
    }
    leds();
    (void)knob_flash;
    if (save_pending && --save_pending == 0) do_save();   /* (two frames: "saving..." is on the screen first) */
}
