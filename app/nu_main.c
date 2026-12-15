/* SPDX-License-Identifier: GPL-3.0-only
 * NUAGE FM-1: the main loop's side. Pages: CLOUD (the four streams on the sound), CATCH (a sound from the cable),
 * FX (the filter, the delay, the tempo), LFO (two of them, onto anything), KEYS (how the keys play the cloud),
 * BLUETOOTH (headphones, a speaker).
 *
 *   CLOUD     K1..K4   the selected stream: POS SIZE DENSITY PITCH (EDIT held: SPRAY SCAN WIDTH LEVEL)
 *             SELECT   which stream (1..4)          ALGO  the room (EDIT: the wander)    PRESETS  the shape (EDIT: backwards)
 *             SEQ      the stream on the beat: DENSITY is then a division (EDIT+SEQ: a dice on the stream)
 *             PLAY     the cloud on / off           EDIT+SCL   the stream on / off
 *   FX        K1..K4   FILTER (left low-pass, right high-pass) RESO TIME FEEDBACK (EDIT: MIX TONE ROOM TEMPO)
 *   LFO       SELECT   LFO 1 / 2   K1..K4 RATE SHAPE DEPTH DEST (EDIT: K1 SYNC, K4 the stream it moves)   SEQ sync
 *   KEYS      K1..K4   ATTACK RELEASE MODE (TRANSPOSE, MONO, POLY) HOLD
 *   SCALE     K1..K4   KEY SCALE SCATTER TUNE (EDIT: K1 the keys on the scale's degrees, K4 find the sound's note again)
 *   anywhere  FX freeze (held, or tapped: latched)   ARP the keys' mode   keys: the pitch (C4: as caught)
 *             OCT-/OCT+ the octave   SAVE   MIDI notes in (USB, the jack) play as the keys; a MIDI clock leads the tempo
 *   CATCH     REC      arm: the next sound from the cable is caught; REC again: stop
 *             K1       LO (long, 8 bit 32 kHz) or HI (short, 16 bit 44.1 kHz)     K2  hear the cable (monitor)
 *   BLUETOOTH SELECT the row, EDIT connect, FX power, SCL scan, SEQ hang up, ARP forget
 *   HOME the cloud, REC the catch, GLO FX then Bluetooth, LFO the LFOs, ENV the keys, SCL the scale */
#include "nu.h"
#include "pl_app.h"
#include "pl_ui.h"
#include "pl_gfx.h"
#include "pl_port.h"
#include "pl_platform.h"

uint8_t pl_leds[NLEDS];

enum { P_CLOUD, P_CATCH, P_BT, P_FX, P_LFO, P_KEYS, P_SCALE, P_PERF };
static int page = P_CLOUD, sel, cap_q = Q_LO, edit2, bt_row, oct, lfo_sel;
static uint32_t prev_buttons, prev_keys, now, toast_until;
static char toast_s[40];
#define K_FREEZE 25                              /* the last black key, F#5: freeze, at once (held: while held, tap: latched) */
static int freeze_latched, want_detect, bt_log, fx_held, fk_held, pf_sel = PF_REPEAT;
static int pf_to;
static const char *const PF_NAMES[PF_N] = {"FREEZE", "REPEAT", "BACK", "TAPE", "OCT +", "OCT -", "CHAOS", "SWARM",
                                           "CRUSH", "GATE", "THROW", "SPACE"};
static int cyc(int v, int d, int n);
static int fx_ok(int t) { char v[16]; return t >= 0 && t < PF_N * 4 && nu_pf_param(t >> 2, t & 3, v, sizeof v) != 0; }
static int fx_next(int t, int d)                          /* the next effect knob an LFO can take (LD_FX) */
{
    int i;
    for (i = 0; i < PF_N * 4; i++) { t = cyc(t, d, PF_N * 4); if (fx_ok(t)) return t; }
    return t;
}
static void fx_tname(int t, char *b, int cap)             /* "THROW TIME" */
{
    char v[16];
    const char *k = fx_ok(t) ? nu_pf_param(t >> 2, t & 3, v, sizeof v) : "?";
    g_fmt(b, cap, "%s %s", PF_NAMES[(t >> 2) % PF_N], k);
}                                         /* 0.7: the effects go on stream pf_to (4: all of them) */
static uint32_t fk_t0;
static uint32_t pf_held, pf_latched, pf_consumed, pf_keys, pf_t0[PF_N];
static int white_of(int i)                       /* key i (0 = F3): its white key's index, -1 a black one */
{
    static const uint8_t W[12] = {1, 0, 1, 0, 1, 1, 0, 1, 0, 1, 0, 1};
    int k, c = 0;
    for (k = 0; k < i; k++) c += W[(53 + k) % 12];
    return W[(53 + i) % 12] ? c : -1;
}
static float knob_flash[4];
static int last_knob = -1;
static uint32_t last_knob_at;

void toast(const char *s) { pl_strncpy(toast_s, s, sizeof toast_s); toast_until = now + 1400u; }

/* ---------------------------------------------------------------- entry points */
/* the save: a header (the sound's form, a checksum, the settings), then the sound */
#define NU_MAGIC 0x3155414Eu              /* "NAU1" */
typedef struct {
    uint32_t magic, len, rate, q, sum, gain_bits, np_size;
    nu_params_t np;
} nu_save_t;
static nu_save_t SV;
#define NP_OLD ((uint32_t)(uintptr_t)&((nu_params_t *)0)->filter)   /* 0.1's settings: up to the freeze */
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
    if (plat_snd_load(&SV, sizeof SV, 0, 0) || SV.magic != NU_MAGIC || SV.np_size < NP_OLD || SV.np_size > sizeof(nu_params_t) ||
        SV.len < 2u || (SV.rate != 32000u && SV.rate != 44100u)) return 0;
    n = SV.len * (SV.q == Q_HI ? 2u : 1u);
    if (n > NU_BYTES) return 0;
    if (plat_snd_load(&SV, sizeof SV, nu_buf(), n) || sum_of(nu_buf(), n) != SV.sum) return 0;
    SND.len = 0;
    SND.q = (uint8_t)SV.q; SND.rate = SV.rate;
    g.u = SV.gain_bits; SND.gain = g.f;
    pl_memcpy(&NP, &SV.np, SV.np_size);  /* (a save from 0.1: the rest keeps its defaults) */
    if (SV.np_size <= (uint32_t)(uintptr_t)&((nu_params_t *)0)->keys) NP.keys = NP.gate ? K_MONO : K_TRANSPOSE;
    NP.keys_down = 0; NP.transpose = 0;
    SND.len = SV.len;
    nu_wave_dirty = 1;
    return 1;
}

void pl_app_init(float sample_rate, uint32_t ms)
{
    nu_engine_init(sample_rate);
    if (!do_load()) nu_demo_sound();
    else if (NP.det_note <= 0.0f) want_detect = 2;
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
static float bipf(float v, int d, float per) { return pl_clampf(v + (float)d * per, -1.0f, 1.0f); }
static float steps(float v, int d, int n) { int k = pl_clampi((int)(v * (float)(n - 1) + 0.5f) + d, 0, n - 1); return (float)k / (float)(n - 1); }
static int cyc(int v, int d, int n) { return ((v + d) % n + n) % n; }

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

static int held_n;
static void knob(int k, int d)
{
    nu_stream_t *s = &NP.st[sel];
    nu_lfo_t *o = &NP.lfo[lfo_sel];
    last_knob = k; last_knob_at = now;
    switch (page) {
    case P_CATCH:
        if (k == 0 && d) { cap_q = d > 0 ? Q_HI : Q_LO; }
        if (k == 1) NP.monitor = stepf(NP.monitor, d, 0.05f);
        break;
    case P_PERF:                                         /* PERFORM: the last effect touched, its four knobs; EDIT: the stream */
        if (!edit2) {
            char tmp[16];
            float *u = &NP.pfp[pf_sel][k];
            if (!nu_pf_param(pf_sel, k, tmp, sizeof tmp)) break;
            if ((pf_sel == PF_REPEAT || pf_sel == PF_GATE) && k == 0) *u = steps(*u, d, 7);
            else if (pf_sel == PF_THROW && k == 0) *u = steps(*u, d, 14);
            else if (pf_sel == PF_REPEAT && k == 2) *u = steps(*u, d, 25);
            else *u = stepf(*u, d, 0.01f);
            break;
        }
        edit2 = 0; page = P_CLOUD;                       /* (EDIT held: the stream's first knobs, as on CLOUD) */
        knob(k, d);
        edit2 = 1; page = P_PERF;
        last_knob = k;
        break;
    case P_CLOUD:
        if (!edit2) {
            if (k == 0) s->pos = pl_wrap01(s->pos + (float)d * 0.004f);
            if (k == 1) s->size = stepf(s->size, d, 0.01f);
            if (k == 2) s->dens = NP.sync[sel] ? steps(s->dens, d, 11) : stepf(s->dens, d, 0.01f);
            if (k == 3) s->pitch = pl_clampi(s->pitch + d, -24, 24);
        } else {
            if (k == 0) s->spray = stepf(s->spray, d, 0.01f);
            if (k == 1) s->scan = bipf(s->scan, d, 0.02f);
            if (k == 2) s->pan = stepf(s->pan, d, 0.02f);
            if (k == 3) s->level = stepf(s->level, d, 0.02f);
        }
        break;
    case P_FX:
        if (!edit2) {
            if (k == 0) { NP.filter = bipf(NP.filter, d, 0.015f); if (pl_absf(NP.filter) < 0.0075f) NP.filter = 0.0f; }
            if (k == 1) NP.reso = stepf(NP.reso, d, 0.01f);
            if (k == 2) NP.dtime = steps(NP.dtime, d, 14);
            if (k == 3) NP.dfb = stepf(NP.dfb, d, 0.01f);
        } else {
            if (k == 0) NP.dmix = stepf(NP.dmix, d, 0.02f);
            if (k == 1) NP.dtone = stepf(NP.dtone, d, 0.02f);
            if (k == 2) NP.room = stepf(NP.room, d, 0.02f);
            if (k == 3) NP.bpm = pl_clampf((float)(int)(NP.bpm + 0.5f) + (float)d, 40.0f, 240.0f);
        }
        break;
    case P_LFO:
        if (!edit2) {
            if (k == 0) o->rate = o->sync ? steps(o->rate, d, 10) : stepf(o->rate, d, 0.01f);
            if (k == 1) o->shape = (uint8_t)cyc(o->shape, d > 0 ? 1 : -1, NLS_N);
            if (k == 2) o->depth = bipf(o->depth, d, 0.02f);
            if (k == 3) {
                int was = o->dest;
                o->dest = (uint8_t)cyc(o->dest, d > 0 ? 1 : -1, LD_N);
                if (o->dest == LD_FX && (was != LD_FX || !fx_ok(o->target))) o->target = (uint8_t)(PF_THROW * 4);   /* (THROW TIME first) */
                if (o->dest != LD_FX && o->target > NU_STREAMS) o->target = NU_STREAMS;
            }
        } else {
            if (k == 0) { o->sync = d > 0; if (o->sync) o->rate = steps(o->rate, 0, 10); }
            if (k == 3) o->target = (uint8_t)(o->dest == LD_FX ? fx_next(o->target, d > 0 ? 1 : -1)
                                                               : cyc(o->target, d > 0 ? 1 : -1, NU_STREAMS + 1));
        }
        break;
    case P_SCALE:
        if (!edit2) {
            if (k == 0) NP.key = (uint8_t)cyc(NP.key, d > 0 ? 1 : -1, 12);
            if (k == 1) NP.scale = (uint8_t)pl_clampi(NP.scale + (d > 0 ? 1 : -1), 0, NU_SCALES - 1);
            if (k == 2) NP.scatter = stepf(NP.scatter, d, 0.01f);
            if (k == 3) NP.tune = pl_clampf((float)(int)(NP.tune * 10.0f + (NP.tune < 0.0f ? -0.5f : 0.5f)) * 0.1f + (float)d * (d > 2 || d < -2 ? 0.5f : 0.1f), -24.0f, 24.0f);
        } else {
            if (k == 0) NP.keymap = d > 0;
            if (k == 3) want_detect = d > 0 ? 1 : -1;
        }
        break;
    case P_KEYS:
        if (k == 0) NP.attack = stepf(NP.attack, d, 0.01f);
        if (k == 1) NP.release = stepf(NP.release, d, 0.01f);
        if (k == 2) NP.keys = (uint8_t)pl_clampi(NP.keys + (d > 0 ? 1 : -1), K_TRANSPOSE, K_POLY);
        if (k == 3) { NP.hold = d > 0; if (!NP.hold) held_n = 0; }
        break;
    default: break;
    }
}

static void note_name(int semis, char *b, int cap);
/* the sound's note: found, the tune brings it onto the nearest C (a key's note is then the note heard); -1: as caught */
static void do_detect(void)
{
    float m;
    char b[40], n[8];
    int w = want_detect;
    want_detect = 0;
    if (w < 0) { NP.tune = 0.0f; toast("tune 0: as caught"); return; }
    if (w == 2) { if (nu_detect(&m)) NP.det_note = m; return; }   /* (a save from before 0.3: its note shown, its tune kept) */
    if (!nu_detect(&m)) { NP.det_note = 0.0f; toast("no clear note: tune by hand"); return; }
    {
        float t = 60.0f - m;
        int c = (int)pl_floorf(m * 100.0f + 0.5f) % 100;
        t -= 12.0f * pl_floorf(t / 12.0f + 0.5f);
        NP.det_note = m;
        NP.tune = t;
        if (c >= 50) c -= 100;
        note_name((int)pl_floorf(m + 0.5f) - 60, n, sizeof n);
        g_fmt(b, sizeof b, "%s %+dc: tuned", n, c);
        toast(b);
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
    if (in->enc[E_K1]) bt_log = in->enc[E_K1] > 0;   /* K1 right: the stack's last lines, left: the list */
    if (pressed(in, B_PLAY)) plat_upd_enter();         /* the update from the phone, over BLE: a boot of its own */
}

/* ---------------------------------------------------------------- the keys: which clouds sound, at which pitch */
/* what is held (or latched), in the order it came: the FM-1's keys (0..NKEYS-1) and MIDI notes (100 + note) */
#define HELD_N 16
static int16_t held_id[HELD_N];
static int8_t held_note[HELD_N];
static int16_t v_id[NU_VOICES] = {-1, -1, -1, -1};
static uint32_t v_age[NU_VOICES], age_ctr;
static int8_t last_note;

static int held_find(int id) { int i; for (i = 0; i < held_n; i++) if (held_id[i] == id) return i; return -1; }
static void held_del(int i) { for (; i < held_n - 1; i++) { held_id[i] = held_id[i + 1]; held_note[i] = held_note[i + 1]; } held_n--; }

static void key_down(int id, int note)
{
    int i = held_find(id);
    if (NP.hold && i >= 0) { held_del(i); return; }   /* latched: a second press lets go */
    if (i >= 0) return;
    if (held_n == HELD_N) held_del(0);
    held_id[held_n] = (int16_t)id; held_note[held_n] = (int8_t)note; held_n++;
    last_note = (int8_t)note;
}
static void key_up(int id)
{
    int i;
    if (NP.hold) return;
    i = held_find(id);
    if (i >= 0) held_del(i);
}

void nu_app_note(uint8_t status, uint8_t note, uint8_t vel)
{
    int on = (status & 0xF0u) == 0x90u && vel > 0u;
    if (on) key_down(100 + note, (int)note - 60);
    else key_up(100 + note);
}

static void voices(void)
{
    int v, i;
    if (NP.keys != K_POLY) {
        for (v = 1; v < NU_VOICES; v++) NV.gate[v] = 0;
        for (v = 0; v < NU_VOICES; v++) v_id[v] = -1;
        if (NP.keys == K_TRANSPOSE) {                    /* the cloud always sounds; the last key held moves it */
            NV.note[0] = (int8_t)(held_n ? held_note[held_n - 1] : NP.hold ? last_note : 0);
            NV.gate[0] = 1;
        } else {                                         /* MONO: it sounds while a key is held, at the last one */
            if (held_n) NV.note[0] = held_note[held_n - 1];
            NV.gate[0] = held_n > 0;
        }
        return;
    }
    /* POLY: a cloud a key. Keys let go: their cloud's release; a new key: a free cloud, else the oldest */
    for (v = 0; v < NU_VOICES; v++) if (v_id[v] < 0 || held_find(v_id[v]) < 0) { v_id[v] = -1; NV.gate[v] = 0; }
    for (i = 0; i < held_n; i++) {
        int best = -1;
        for (v = 0; v < NU_VOICES; v++) if (v_id[v] == held_id[i]) break;
        if (v < NU_VOICES) continue;
        for (v = 0; v < NU_VOICES; v++)                  /* free: the quietest */
            if (v_id[v] < 0 && (best < 0 || nu_voice_level(v) < nu_voice_level(best))) best = v;
        if (best < 0) for (v = 0; v < NU_VOICES; v++) if (best < 0 || v_age[v] < v_age[best]) best = v;
        v_id[best] = held_id[i]; v_age[best] = ++age_ctr;
        NV.note[best] = held_note[i];
        NV.gate[best] = 1;
    }
}

static void controls(const pl_input_t *in)
{
    int k, i;
    uint32_t keys = in->keys;
    if (pressed(in, B_HOME)) page = P_CLOUD;
    if (pressed(in, B_GLO)) page = page == P_FX ? P_BT : page == P_BT ? P_CLOUD : P_FX;
    if (pressed(in, B_LFO)) page = page == P_LFO ? P_CLOUD : P_LFO;
    if (pressed(in, B_ENV)) page = page == P_KEYS ? P_CLOUD : P_KEYS;
    if (page != P_BT && !held(in, B_EDIT) && pressed(in, B_SCL)) page = page == P_SCALE ? P_CLOUD : P_SCALE;
    if (pressed(in, B_REC)) {
        if (page != P_CATCH) { page = P_CATCH; }
        else if (nu_capture_state() == CAP_IDLE) nu_capture_arm(cap_q);
        else nu_capture_stop();
    }
    if (page == P_BT) { bt_controls(in); return; }

    edit2 = held(in, B_EDIT);
    for (k = 0; k < 4; k++) if (in->enc[E_K1 + k]) knob(k, in->enc[E_K1 + k]);
    if (pressed(in, B_PLAY)) NP.running = !NP.running;
    if (page != P_CATCH) {
        if (in->enc[E_SELECT]) {
            if (page == P_LFO) lfo_sel = cyc(lfo_sel, in->enc[E_SELECT] > 0 ? 1 : -1, NU_LFOS);
            else if (page == P_PERF && !edit2) {          /* PERFORM: the stream the effects go on, 1..4, then all */
                char t[28];
                pf_to = cyc(pf_to, in->enc[E_SELECT] > 0 ? 1 : -1, 5);
                if (pf_to < 4) sel = pf_to;
                if (pf_to < 4) g_fmt(t, sizeof t, "effects on stream %d", pf_to + 1); else g_fmt(t, sizeof t, "effects on all streams");
                toast(t);
            } else { sel = (sel + in->enc[E_SELECT] % 4 + 8) & 3; pf_to = sel; }
        }
        if (in->enc[E_ALGO]) {
            if (page == P_CLOUD && edit2) NP.st[sel].drift = stepf(NP.st[sel].drift, in->enc[E_ALGO], 0.02f);
            else NP.room = stepf(NP.room, in->enc[E_ALGO], 0.02f);
        }
        if (in->enc[E_PRESETS]) {
            if (page == P_CLOUD && edit2) NP.st[sel].rev = stepf(NP.st[sel].rev, in->enc[E_PRESETS], 0.05f);
            else NP.shape = stepf(NP.shape, in->enc[E_PRESETS], 0.05f);
        }
        if (edit2 && pressed(in, B_SCL)) { NP.st[sel].on = !NP.st[sel].on; toast(NP.st[sel].on ? "stream on" : "stream off"); }
        if (pressed(in, B_SEQ)) {
            if (page == P_LFO) { nu_lfo_t *o = &NP.lfo[lfo_sel]; o->sync = !o->sync; if (o->sync) o->rate = steps(o->rate, 0, 10); toast(o->sync ? "LFO on the beat" : "LFO free"); }
            else if (edit2) { dice(&NP.st[sel]); toast("dice"); }
            else {
                NP.sync[sel] = !NP.sync[sel];
                if (NP.sync[sel]) NP.st[sel].dens = steps(NP.st[sel].dens, 0, 11);
                toast(NP.sync[sel] ? "on the beat" : "free");
            }
        }
        if (pressed(in, B_SAVE)) { save_pending = 3; toast("saving..."); }
        if (pressed(in, B_ARP)) {
            static const char *const M[3] = {"keys transpose", "keys play: mono", "keys play: poly"};
            NP.keys = (uint8_t)cyc(NP.keys, 1, 3);
            toast(M[NP.keys]);
        }
        if (pressed(in, B_OCTDN)) oct = pl_clampi(oct - 1, -2, 2);
        if (pressed(in, B_OCTUP)) oct = pl_clampi(oct + 1, -2, 2);
        if (pressed(in, B_FX)) {                         /* FX: the PERFORM page, and back; EDIT+FX: every effect off */
            if (edit2) { pf_latched = 0; freeze_latched = 0; toast("all off"); }
            else page = page == P_PERF ? P_CLOUD : P_PERF;
        }
    }
    fx_held = page == P_PERF;
    /* the keys (C4, key 7: as caught); on PERFORM a white key: its effect, while held, a tap latches it */
    for (i = 0; i < NKEYS; i++) {
        uint32_t b = 1u << i;
        int w;
        if (i == K_FREEZE) {                             /* never a note: the freeze */
            if ((keys & b) && !(prev_keys & b)) { fk_held = 1; fk_t0 = now; }
            if (!(keys & b) && (prev_keys & b)) {
                fk_held = 0;
                if (now - fk_t0 < 250u) freeze_latched = !freeze_latched;
            }
            continue;
        }
        if ((keys & b) && !(prev_keys & b)) {
            if (fx_held && page != P_CATCH && (w = white_of(i)) >= 0 && w < PF_N) {
                uint32_t e = 1u << w;
                uint8_t tg = (uint8_t)(pf_to < 4 ? 1u << pf_to : 15u);
                pf_keys |= b;
                pf_sel = w;
                if ((pf_latched & e) && nu_pf_tgt[w] != tg) { nu_pf_tgt[w] = tg; pf_consumed |= e; }   /* (latched elsewhere: moved here) */
                else if (pf_latched & e) { pf_latched &= ~e; pf_consumed |= e; }
                else { nu_pf_tgt[w] = tg; pf_held |= e; pf_t0[w] = now; }
            } else key_down(i, (NP.keymap ? nu_scale_degree(i - 7) : i - 7) + 12 * oct);
        }
        if (!(keys & b) && (prev_keys & b)) {
            if (pf_keys & b) {
                uint32_t e = 1u << white_of(i);
                pf_keys &= ~b;
                if ((pf_held & e) && !(pf_consumed & e) && now - pf_t0[white_of(i)] < 250u) pf_latched |= e;
                pf_held &= ~e; pf_consumed &= ~e;
            } else key_up(i);
        }
    }
    nu_pfx = pf_held | pf_latched;
    NP.freeze = (uint8_t)(freeze_latched || (fk_held && now - fk_t0 >= 250u));   /* (F#5: all; the grid's FREEZE: its streams) */
    if (!NP.hold && !(keys & ~(1u << K_FREEZE))) {                             /* (MIDI notes stay until their note off) */
        for (i = held_n - 1; i >= 0; i--) if (held_id[i] < 100) held_del(i);
    }
    NP.keys_down = held_n > 0;
    NP.gate = NP.keys == K_MONO;
    voices();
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
    {   /* the battery: its charge in figures ("USB" plugged in to a host) */
        int p = plat_battery();
        if (plat_usb_power()) g_fmt(b, sizeof b, "USB");
        else if (p >= 0) g_fmt(b, sizeof b, "%d%%", p);
        else b[0] = 0;
        if (b[0]) {                                       /* (a plain outline before it: the battery's figure, not the load's) */
            int x = GW - 62 - g_text_w(b) - 18;
            g_rect(x, 4, 13, 8, C_PAPER);
            g_fill(x + 13, 6, 2, 4, C_PAPER);
        }
        g_text_r(b, GW - 62, 2, C_PAPER);
    }
}

/* the sound, shaken where the grains hit it: each live grain kicks its columns (and their neighbours), the kick dies
 * away frame by frame; a kicked column swells and trembles */
static uint8_t shake[NU_WAVE_W];
static void shake_hit(const float *gp, int n)
{
    int c, i;
    for (c = 0; c < NU_WAVE_W; c++) shake[c] = (uint8_t)(shake[c] * 3 / 4);
    for (i = 0; i < n; i++) {
        int x = (int)(gp[i] * (float)NU_WAVE_W), d;
        for (d = -3; d <= 3; d++) {
            int cc = x + d, add = 40 - 9 * (d < 0 ? -d : d);
            if (cc < 0 || cc >= NU_WAVE_W) continue;
            shake[cc] = (uint8_t)pl_mini(255, shake[cc] + add);
        }
    }
}
static void draw_wave(int x0, int y0, int h)
{
    static uint32_t rnd = 12345u;
    int c, mid = y0 + h / 2;
    if (SND.len < 2u) { g_text_c("no sound yet: REC", GW / 2, mid - 6, C_INK); return; }
    for (c = 0; c < NU_WAVE_W; c++) {
        int k = shake[c], hi = (int)nu_wave_hi[c] - 128, lo = (int)nu_wave_lo[c] - 128, j = 0, a, b;
        if (k) {
            hi = hi * (256 + k) / 256; lo = lo * (256 + k) / 256;   /* (swollen) */
            rnd = rnd * 1103515245u + 12345u;
            j = (int)((rnd >> 16) % (uint32_t)(1 + k / 24)) - k / 48;   /* (trembling) */
        }
        a = mid + j - hi * (h / 2) / 128; b = mid + j - lo * (h / 2) / 128;
        if (b < a) { int t = a; a = b; b = t; }
        a = pl_clampi(a, y0 - 3, y0 + h + 3); b = pl_clampi(b, y0 - 3, y0 + h + 3);
        g_fill(x0 + c, a, 1, b - a + 1, C_INK);
    }
}

/* the blue below: a title, four knobs (their names, values, bars; a bipolar one from its middle), a foot line */
static void knob_panel(const char *title, const char *const nm[4], char val[4][12], const float fr[4], const uint8_t bp[4], const char *foot)
{
    int i;
    char b[24];
    g_caps(title, 6, Y_LOW + 4, 2, C_INK);
    if (edit2) g_text_r("EDIT", GW - 6, Y_LOW + 6, C_INK);
    for (i = 0; i < 4; i++) {
        int x = 4 + i * 59;
        g_text(nm[i], x, Y_LOW + 26, C_INK);
        g_caps(val[i], x, Y_LOW + 40, g_caps_w(val[i], 2) > 56 ? 1 : 2, C_INK);
        if (bp[i]) {
            float c = pl_clampf(fr[i], 0.0f, 1.0f);
            int m = x + 27, e = x + 1 + (int)(52.0f * c);
            g_rect(x, Y_LOW + 60, 54, 6, C_INK);
            overlay(e < m ? e : m, Y_LOW + 61, e < m ? m - e : e - m, 4);
            g_fill(m, Y_LOW + 59, 1, 8, C_INK);
        } else bar(x, Y_LOW + 60, 54, fr[i]);
        if (last_knob == i && now - last_knob_at < 600u) g_rect(x - 2, Y_LOW + 23, 58, 46, C_INK);
    }
    (void)b;
    if (foot) g_text(foot, 4, Y_LOW + 74, C_INK);
}

static float grain_frac(const nu_stream_t *p)        /* a grain's length, as a part of the sound */
{
    float dur = 0.008f * pl_powf(125.0f, p->size), sp = (float)SND.rate * pl_exp2f((float)p->pitch / 12.0f);
    return SND.len > 1u ? dur * sp / (float)SND.len : 0.0f;
}

static void draw_cloud(void)
{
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
    n = nu_grain_dots(gp, gs, NU_GRAINS);
    shake_hit(gp, n);
    draw_wave(wx, Y_WAVE + 4, H_WAVE - 8);
    /* the live grains: black dots on the sound, a row per stream */
    for (i = 0; i < n; i++) {
        int x = wx + (int)(gp[i] * (float)NU_WAVE_W), y = Y_WAVE + 10 + gs[i] * 24;
        g_disc(x, y, 2, C_INK);
    }
    /* the lanes, in the pink: each stream's spray around its head */
    for (s = 0; s < NU_STREAMS; s++) {
        const nu_stream_t *p = &NP.st[s];
        int y = Y_LANE + 4 + s * 9, hx = wx + (int)(nu_stream_head(s) * (float)NU_WAVE_W);
        int sw = (int)(p->spray * (float)NU_WAVE_W);
        if (page == P_PERF ? pf_to == 4 || s == pf_to : s == sel) g_fill(0, y - 1, 3, 8, C_INK);
        g_rect(wx, y, NU_WAVE_W, 7, C_INK);
        if (!p->on || p->level <= 0.0f) { g_dither(wx + 1, y + 1, NU_WAVE_W - 2, 5); continue; }
        if (sw > 0) overlay(pl_clampi(hx - sw / 2, wx + 1, wx + NU_WAVE_W - 2), y + 1, pl_mini(sw, NU_WAVE_W - 2), 5);
        g_fill(hx - 1, y - 1, 3, 9, C_INK);
    }
    /* below, in the blue: the selected stream */
    g_fmt(b, sizeof b, "STREAM %d%s", sel + 1, cur->on ? "" : " OFF");
    {
        static const char *const N1[4] = {"POS", "SIZE", "DENS", "PITCH"}, *const N2[4] = {"SPRAY", "SCAN", "WIDTH", "LEVEL"};
        char v[4][12];
        float f[4];
        uint8_t bp[4] = {0, 0, 0, 0};
        char foot[40];
        if (!edit2) {
            f[0] = cur->pos; f[1] = cur->size; f[2] = cur->dens; f[3] = ((float)cur->pitch + 24.0f) / 48.0f; bp[3] = 1;
            g_fmt(v[0], 12, "%d", (int)(f[0] * 100.0f + 0.5f)); g_fmt(v[1], 12, "%d", (int)(f[1] * 100.0f + 0.5f));
            if (NP.sync[sel]) g_fmt(v[2], 12, "%s", nu_sync_name(cur->dens)); else g_fmt(v[2], 12, "%d", (int)(f[2] * 100.0f + 0.5f));
            g_fmt(v[3], 12, "%+d", cur->pitch);
            g_fmt(foot, sizeof foot, "%sROOM %d  SHAPE %d  %s", NP.sync[sel] ? "SYNC  " : "", (int)(NP.room * 100.0f), (int)(NP.shape * 100.0f),
                  NP.keys == K_POLY ? "POLY" : NP.keys == K_MONO ? "MONO" : "");
        } else {
            f[0] = cur->spray; f[1] = (cur->scan + 1.0f) * 0.5f; f[2] = cur->pan; f[3] = cur->level; bp[1] = 1;
            g_fmt(v[0], 12, "%d", (int)(f[0] * 100.0f + 0.5f)); g_fmt(v[1], 12, "%+d", (int)(cur->scan * 100.0f));
            g_fmt(v[2], 12, "%d", (int)(f[2] * 100.0f + 0.5f)); g_fmt(v[3], 12, "%d", (int)(f[3] * 100.0f + 0.5f));
            g_fmt(foot, sizeof foot, "ALGO WANDER %d  PRESETS BACK %d", (int)(cur->drift * 100.0f + 0.5f), (int)(cur->rev * 100.0f + 0.5f));
        }
        knob_panel(b, edit2 ? N2 : N1, v, f, bp, foot);
        {   /* the freeze key's mark: a snowflake (filled when frozen), its key */
            int x = 156, y = Y_LOW + 4, c = x + 6, m = y + 6;
            if (NP.freeze) g_fill(x - 2, y - 2, 52, 16, C_INK);
            g_line(c - 6, m, c + 6, m, NP.freeze ? C_PAPER : C_INK);
            g_line(c, m - 6, c, m + 6, NP.freeze ? C_PAPER : C_INK);
            g_line(c - 4, m - 4, c + 4, m + 4, NP.freeze ? C_PAPER : C_INK);
            g_line(c - 4, m + 4, c + 4, m - 4, NP.freeze ? C_PAPER : C_INK);
            g_text("F#5", x + 16, y + 2, NP.freeze ? C_PAPER : C_INK);
        }
    }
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

static void note_name(int semis, char *b, int cap)
{
    static const char *const N[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    int n = 60 + semis;
    if (n < 0) n = 0;
    g_fmt(b, cap, "%s%d", N[n % 12], n / 12 - 1);
}

static void tempo_text(char *b, int cap)
{
    g_fmt(b, cap, "%s %d", nu_clock_ext() ? "EXT" : "BPM", (int)(nu_clock_bpm() + 0.5f));
}

/* FX: the filter's curve over the sound's band, the delay's echoes, left and right */
static void draw_fx(void)
{
    static const char *const N1[4] = {"FILTER", "RESO", "TIME", "FEEDBK"}, *const N2[4] = {"MIX", "TONE", "ROOM", "TEMPO"};
    char v[4][12], b[24];
    float f[4];
    uint8_t bp[4] = {0, 0, 0, 0};
    int x, px = -1, py = 0, n;
    float c = NP.filter, hz = c > 0.0f ? 20.0f * pl_exp2f(c * 9.5f) : 20.0f * pl_exp2f((1.0f + c) * 9.9f);
    float rs = NP.reso * pl_minf(1.0f, pl_absf(c) * 8.0f), kd = 2.0f - 1.93f * rs;
    top_line("NUAGE  FX");
    tempo_text(b, sizeof b);
    g_text(b, 6, Y_WAVE + 4, C_INK);
    g_text(c == 0.0f ? "OPEN" : c < 0.0f ? "LOW-PASS" : "HIGH-PASS", 6, Y_WAVE + 16, C_INK);
    /* |H| of the filter, 20 Hz .. 20 kHz, 0 dB at the middle line */
    for (x = 0; x < NU_WAVE_W; x += 2) {
        float fq = 20.0f * pl_exp2f((float)x / (float)NU_WAVE_W * 9.97f), w = fq / hz, m, db;
        float re = 1.0f - w * w, im = kd * w;
        m = c == 0.0f ? 1.0f : (c < 0.0f ? 1.0f : w * w) / pl_maxf(0.0001f, pl_powf(re * re + im * im, 0.5f));
        db = 20.0f * pl_log2f(pl_maxf(m, 0.0001f)) * 0.30103f;
        n = Y_WAVE + 52 - (int)(db * 1.6f);
        n = pl_clampi(n, Y_WAVE + 2, Y_WAVE + H_WAVE - 2);
        if (px >= 0) g_line(px, py, 4 + x, n, C_INK);
        overlay(4 + x, n, 2, Y_WAVE + H_WAVE - 2 - n);
        px = 4 + x; py = n;
    }
    /* the echoes: a tick each, left above, right below, as loud as the feedback leaves them */
    {
        char d[20];
        float sec = 0.0f, a = NP.dmix > 0.0f ? 1.0f : 0.0f;
        int e, xx;
        const char *nm = nu_delay_name(d, sizeof d);
        {   /* the time in seconds, from its name's place in the list (as the engine counts it) */
            int k = pl_clampi((int)(NP.dtime * 13.0f + 0.5f), 0, 13);
            static const float MS[14] = {5, 10, 20, 40, 80, 0, 0, 0, 0, 0, 0, 0, 0, 0};
            static const float BT[14] = {0, 0, 0, 0, 0, 0.125f, 1.0f / 6.0f, 0.25f, 1.0f / 3.0f, 0.375f, 0.5f, 2.0f / 3.0f, 0.75f, 1.0f};
            sec = MS[k] > 0.0f ? MS[k] * 0.001f : BT[k] * 60.0f / nu_clock_bpm();
            if (sec > 0.37f) sec = 0.37f;
        }
        g_rect(4, Y_LANE + 2, NU_WAVE_W, 36, C_INK);
        g_fill(4, Y_LANE + 20, NU_WAVE_W, 1, C_INK);
        for (e = 1; e < 40 && a > 0.03f; e++) {
            xx = 4 + (int)(sec * (float)e / 2.0f * (float)NU_WAVE_W);
            if (xx >= 4 + NU_WAVE_W) break;
            if (e & 1) g_fill(xx, Y_LANE + 20 - (int)(12.0f * a) - 1, 3, (int)(12.0f * a) + 1, C_INK);
            else g_fill(xx, Y_LANE + 21, 3, (int)(12.0f * a) + 1, C_INK);
            a *= NP.dfb;
        }
        g_text_r(NP.dmix > 0.0f ? nm : "DELAY MIX 0", GW - 6, Y_WAVE + 4, C_INK);
        if (NP.dmix > 0.0f) g_text_r("DELAY", GW - 6, Y_WAVE + 16, C_INK);
    }
    if (!edit2) {
        f[0] = (NP.filter + 1.0f) * 0.5f; bp[0] = 1; f[1] = NP.reso; f[2] = NP.dtime; f[3] = NP.dfb;
        g_fmt(v[0], 12, "%+d", (int)(NP.filter * 100.0f)); g_fmt(v[1], 12, "%d", (int)(NP.reso * 100.0f + 0.5f));
        { char d[20]; int k; nu_delay_name(d, sizeof d); for (k = 0; d[k] && d[k] != '>' && k < 11; k++) v[2][k] = d[k]; v[2][k] = 0; }
        g_fmt(v[3], 12, "%d", (int)(NP.dfb * 100.0f + 0.5f));
    } else {
        f[0] = NP.dmix; f[1] = NP.dtone; f[2] = NP.room; f[3] = (NP.bpm - 40.0f) / 200.0f;
        g_fmt(v[0], 12, "%d", (int)(NP.dmix * 100.0f + 0.5f)); g_fmt(v[1], 12, "%d", (int)(NP.dtone * 100.0f + 0.5f));
        g_fmt(v[2], 12, "%d", (int)(NP.room * 100.0f + 0.5f)); g_fmt(v[3], 12, "%d", (int)(NP.bpm + 0.5f));
    }
    knob_panel(edit2 ? "DELAY  ROOM  TEMPO" : "FILTER  DELAY", edit2 ? N2 : N1, v, f, bp,
               nu_clock_ext() ? "the tempo: the MIDI clock's" : "GLO: Bluetooth   HOME: the cloud");
}

/* LFO: both, as they moved lately (the selected one bold), what each moves */
static const char *const LD_NAMES[LD_N] = {"OFF", "POS", "SIZE", "DENS", "PITCH", "SPRAY", "WIDTH", "LEVEL", "FILTER", "RESO", "TIME", "FEEDBK", "ROOM", "FX"};
static const char *const LS_NAMES[NLS_N] = {"SINE", "TRI", "SAW", "RAMP", "SQUARE", "S&H", "DRIFT"};
static int8_t lfo_hist[NU_LFOS][NU_WAVE_W / 2];
static uint8_t lfo_hw;
static void draw_lfo(void)
{
    static const char *const N1[4] = {"RATE", "SHAPE", "DEPTH", "DEST"}, *const N2[4] = {"SYNC", "", "", "STREAM"}, *const N2F[4] = {"SYNC", "", "", "KNOB"};
    char v[4][12], b[32], rb[16];
    float f[4];
    uint8_t bp[4] = {0, 0, 0, 0};
    int i, x, k;
    const nu_lfo_t *o = &NP.lfo[lfo_sel];
    top_line("NUAGE  LFO");
    for (k = 0; k < NU_LFOS; k++) lfo_hist[k][lfo_hw] = (int8_t)(nu_lfo_value(k) * 40.0f);
    lfo_hw = (uint8_t)((lfo_hw + 1u) % (NU_WAVE_W / 2));
    g_fill(4, Y_WAVE + H_WAVE / 2, NU_WAVE_W, 1, C_INK);
    for (k = 0; k < NU_LFOS; k++) {
        int py = 0;
        for (x = 0; x < NU_WAVE_W / 2; x++) {
            int y = Y_WAVE + H_WAVE / 2 - lfo_hist[k][(lfo_hw + x) % (NU_WAVE_W / 2)];
            if (k == lfo_sel) { if (x) g_line(4 + 2 * (x - 1), py, 4 + 2 * x, y, C_INK); if (x) g_line(4 + 2 * (x - 1), py + 1, 4 + 2 * x, y + 1, C_INK); }
            else if (!(x & 1)) overlay(4 + 2 * x, y - 1, 2, 3);
            py = y;
        }
    }
    for (k = 0; k < NU_LFOS; k++) {
        const nu_lfo_t *q = &NP.lfo[k];
        int y = Y_LANE + 4 + k * 18;
        if (k == lfo_sel) overlay(0, y - 2, GW, 16);
        if (q->dest == LD_FX) fx_tname(q->target, rb, sizeof rb);
        else if (q->target >= NU_STREAMS) g_fmt(rb, sizeof rb, "ALL");
        else g_fmt(rb, sizeof rb, "S%d", q->target + 1);
        if (q->dest == LD_FX) g_fmt(b, sizeof b, "%d %s > %s", k + 1, LS_NAMES[q->shape], rb);
        else g_fmt(b, sizeof b, "%d %s > %s %s", k + 1, LS_NAMES[q->shape], LD_NAMES[q->dest], q->dest && q->dest < LD_FILTER ? rb : "");
        g_text(b, 6, y + 2, C_INK);
        g_text_r(nu_lfo_rate_name(q, rb, sizeof rb), GW - 6, y + 2, C_INK);
    }
    for (i = 0; i < 4; i++) v[i][0] = 0, f[i] = 0.0f;
    if (!edit2) {
        f[0] = o->rate; f[1] = (float)o->shape / (float)(NLS_N - 1); f[2] = (o->depth + 1.0f) * 0.5f; bp[2] = 1; f[3] = (float)o->dest / (float)(LD_N - 1);
        g_fmt(v[0], 12, "%s", nu_lfo_rate_name(o, rb, sizeof rb)); g_fmt(v[1], 12, "%s", LS_NAMES[o->shape]);
        g_fmt(v[2], 12, "%+d", (int)(o->depth * 100.0f)); g_fmt(v[3], 12, "%s", LD_NAMES[o->dest]);
    } else {
        f[0] = o->sync ? 1.0f : 0.0f; f[3] = o->dest == LD_FX ? (float)o->target / (float)(PF_N * 4 - 1) : (float)o->target / (float)NU_STREAMS;
        g_fmt(v[0], 12, "%s", o->sync ? "ON" : "OFF");
        if (o->dest == LD_FX) fx_tname(o->target, v[3], 12);
        else if (o->target >= NU_STREAMS) g_fmt(v[3], 12, "ALL"); else g_fmt(v[3], 12, "S%d", o->target + 1);
    }
    g_fmt(b, sizeof b, "LFO %d%s", lfo_sel + 1, o->sync ? "  SYNC" : "");
    knob_panel(b, edit2 ? (o->dest == LD_FX ? N2F : N2) : N1, v, f, bp, "SELECT: LFO 1/2   SEQ: on the beat");
}

/* KEYS: the four clouds the keys can hold, how loud each is now, at which note */
static void draw_keys(void)
{
    static const char *const N1[4] = {"ATTACK", "RELEASE", "MODE", "HOLD"}, *const MODES[3] = {"TRANSP", "MONO", "POLY"};
    char v[4][12], b[24];
    float f[4], sa = 0.001f * pl_powf(4000.0f, NP.attack), sr = 0.01f * pl_powf(800.0f, NP.release);
    uint8_t bp[4] = {0, 0, 0, 0};
    int i;
    top_line("NUAGE  KEYS");
    for (i = 0; i < NU_VOICES; i++) {
        int x = 10 + i * 58, h = nu_voice_level(i) * (H_WAVE - 30) / 100, on = NV.gate[i] && NP.running;
        if (NP.keys != K_POLY && i) { g_dither(x, Y_WAVE + 6, 44, H_WAVE - 30); continue; }
        g_rect(x, Y_WAVE + 6, 44, H_WAVE - 30, C_INK);
        overlay(x + 1, Y_WAVE + 6 + (H_WAVE - 30) - h, 42, h);
        if (on) g_fill(x, Y_WAVE + H_WAVE - 22, 44, 3, C_INK);
        note_name(NV.note[i] + 0, b, sizeof b);
        g_caps(b, x + 2, Y_WAVE + H_WAVE - 16, 2, C_INK);
    }
    g_caps(MODES[NP.keys], 6, Y_LANE + 6, 3, C_INK);
    g_fmt(b, sizeof b, "%s OCT %+d", NP.hold ? "HOLD" : "", oct);
    g_text_r(b, GW - 6, Y_LANE + 14, C_INK);
    f[0] = NP.attack; f[1] = NP.release; f[2] = (float)NP.keys / 2.0f; f[3] = NP.hold ? 1.0f : 0.0f;
    if (sa < 1.0f) g_fmt(v[0], 12, "%dMS", (int)(sa * 1000.0f + 0.5f)); else g_fmt(v[0], 12, "%d.%dS", (int)sa, (int)(sa * 10.0f) % 10);
    if (sr < 1.0f) g_fmt(v[1], 12, "%dMS", (int)(sr * 1000.0f + 0.5f)); else g_fmt(v[1], 12, "%d.%dS", (int)sr, (int)(sr * 10.0f) % 10);
    g_fmt(v[2], 12, "%s", MODES[NP.keys]); g_fmt(v[3], 12, "%s", NP.hold ? "ON" : "OFF");
    knob_panel("THE KEYS", N1, v, f, bp, "ARP: the mode   ENV: the cloud");
}

/* SCALE: an octave of keys from the tonic, the scale's lit, the grains playing on them; the sound's note */
static void draw_scale(void)
{
    static const char *const N1[4] = {"KEY", "SCALE", "SPREAD", "TUNE"}, *const N2[4] = {"KEYMAP", "", "", "FIND"};
    static const uint8_t BLACK[12] = {0, 1, 0, 1, 0, 0, 1, 0, 1, 0, 1, 0};
    static const char *const NN[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    char v[4][12], b[32];
    float f[4];
    uint8_t bp[4] = {0, 0, 0, 1}, cnt[12];
    uint16_t m = nu_scale_mask(NP.scale);
    int i, x0 = 6, kw = 19;
    top_line("NUAGE  SCALE");
    nu_pc_counts(cnt);
    for (i = 0; i < 12; i++) {                           /* C..B, as columns: tall white, short black */
        int pc = i, in = (m >> ((pc - NP.key + 12) % 12)) & 1u, x = x0 + i * kw, top = Y_WAVE + 4, h = BLACK[pc] ? 46 : 66;
        g_rect(x, top, kw - 2, h, C_INK);
        if (in) overlay(x + 1, top + 1, kw - 4, h - 2);
        if (cnt[pc]) g_disc(x + kw / 2 - 1, top + h - 8, cnt[pc] > 3 ? 5 : 2 + cnt[pc] / 2, C_INK);
        if (pc == NP.key) g_fill(x, Y_WAVE + 72, kw - 2, 3, C_INK);
        g_text_c(NN[pc], x + kw / 2 - 1, Y_WAVE + 78, C_INK);
    }
    if (NP.det_note > 0.0f) {
        int c = (int)pl_floorf(NP.det_note * 100.0f + 0.5f) % 100;
        char n[8];
        if (c >= 50) c -= 100;
        note_name((int)pl_floorf(NP.det_note + 0.5f) - 60, n, sizeof n);
        g_fmt(b, sizeof b, "SOUND %s %+dC", n, c);
    } else g_fmt(b, sizeof b, "SOUND: NOTE NOT FOUND");
    g_caps(b, 6, Y_LANE + 6, 2, C_INK);
    g_fmt(b, sizeof b, "%s%s", NP.keymap ? "KEYS ON THE SCALE  " : "", NP.scale ? "" : "NO SCALE");
    g_text(b, 6, Y_LANE + 26, C_INK);
    if (!edit2) {
        f[0] = (float)NP.key / 11.0f; f[1] = (float)NP.scale / (float)(NU_SCALES - 1); f[2] = NP.scatter; f[3] = (NP.tune + 12.0f) / 24.0f;
        g_fmt(v[0], 12, "%s", NN[NP.key]); g_fmt(v[1], 12, "%s", nu_scale_name(NP.scale));
        g_fmt(v[2], 12, "%d", (int)(NP.scatter * 100.0f + 0.5f));
        g_fmt(v[3], 12, "%s%d.%d", NP.tune < 0.0f ? "-" : "+", (int)pl_absf(NP.tune), (int)(pl_absf(NP.tune) * 10.0f + 0.5f) % 10);
    } else {
        for (i = 0; i < 4; i++) { v[i][0] = 0; f[i] = 0.0f; }
        bp[3] = 0;
        f[0] = NP.keymap ? 1.0f : 0.0f;
        g_fmt(v[0], 12, "%s", NP.keymap ? "ON" : "OFF"); g_fmt(v[3], 12, "> <");
    }
    knob_panel(edit2 ? "EDIT+K4: > FIND  < 0" : "THE SCALE", edit2 ? N2 : N1, v, f, bp, "SCL: back   EDIT+SCL: stream off");
}

/* PERFORM: the twelve effects in the cloud page's bottom (the cloud above stays seen), on the white keys F3 .. C5; under
 * them the last one touched, its four knobs */
static void draw_perform(void)
{
    static const char *const N[PF_N] = {"FREEZE", "REPEAT", "BACK", "TAPE", "OCT +", "OCT -", "CHAOS", "SWARM",
                                        "CRUSH", "GATE", "THROW", "SPACE"};
    int e, k;
    uint32_t on = nu_pfx | (NP.freeze ? 1u : 0u);
    g_plane(1); g_fill(0, Y_LOW, GW, GH - Y_LOW, C_PAPER); g_plane(0);
    g_fill(0, Y_LOW, GW, GH - Y_LOW, C_PAPER);
    for (e = 0; e < PF_N; e++) {
        int x = 2 + (e & 3) * 59, y = Y_LOW + 2 + (e >> 2) * 19;
        if ((on >> e) & 1u) {
            g_fill(x, y, 56, 17, C_INK);
            g_text_c(N[e], x + 29, y + 4, C_PAPER);
            if (e != PF_FREEZE || (nu_pfx & 1u)) {           /* its streams: four dots down the left, as the lanes above */
                int q;
                for (q = 0; q < NU_STREAMS; q++)
                    if ((nu_pf_tgt[e] >> q) & 1u) g_fill(x + 2, y + 2 + q * 4, 3, 3, C_PAPER);
            }
            if ((pf_latched >> e) & 1u || (e == PF_FREEZE && freeze_latched)) g_rect(x + 1, y + 1, 54, 15, C_PAPER);
        } else {
            g_rect(x, y, 56, 17, C_INK);
            g_text_c(N[e], x + 28, y + 4, C_INK);
        }
        if (e == pf_sel) { g_fill(x, y + 17, 56, 2, C_INK); }
    }
    for (k = 0; k < 4; k++) {                            /* the selected one's knobs */
        char v[16];
        const char *nm = nu_pf_param(pf_sel, k, v, sizeof v);
        int x = 4 + k * 59;
        if (!nm) continue;
        g_text(nm, x, Y_LOW + 61, C_INK);
        g_text(v, x, Y_LOW + 73, C_INK);
        if (last_knob == k && now - last_knob_at < 600u) overlay(x - 2, Y_LOW + 59, 58, 26);
    }
}

static void draw_bt(void)
{
    char name[18], b[32];
    int r, rows = plat_bta_rows();
    top_line("NUAGE  BLUETOOTH");
    if (!plat_bta_avail()) { g_text("no Bluetooth in this build", 6, 40, C_INK); return; }
    g_fmt(b, sizeof b, "%s  %s", plat_bta_on() ? "ON" : "OFF", plat_bta_status());
    g_caps(b, 6, 26, 2, C_INK);
    g_fmt(b, sizeof b, "bat %d", plat_battery_raw());
    g_text_r(b, GW - 6, 30, C_INK);
    if (bt_log) {                                         /* the stack's last lines, the newest at the top */
        char l[44];
        for (r = 0; r < 12 && plat_bta_log(r, l, sizeof l); r++) g_text(l, 2, 46 + r * 14, C_INK);
        g_text("K1 left: the list", 6, 220, C_INK);
        return;
    }
    for (r = 0; r < rows && r < 8; r++) {
        int k = plat_bta_row(r, name), y = 56 + r * 18;
        if (!k) continue;
        if (r == bt_row) g_fill(0, y - 2, GW, 16, C_INK);
        g_fmt(b, sizeof b, "%s %s", k == 1 ? "*" : " ", name);
        g_text(b, 8, y, r == bt_row ? C_PAPER : C_INK);
    }
    if (!rows) g_text("SCL: look for headphones", 6, 60, C_INK);
    g_text("FX power  SEL scan  EDIT connect", 6, 206, C_INK);
    g_text("SEQ hang up  ARP forget  (* known)", 6, 220, C_INK);
    g_text("PLAY: update from the phone (BLE)", 6, 192, C_INK);
}

static void leds(void)
{
    int i;
    pl_memset(pl_leds, 0, sizeof pl_leds);
    pl_leds[B_PLAY] = NP.running ? LED_ON : LED_GLOW;
    pl_leds[B_REC] = nu_capture_state() == CAP_REC ? LED_ON : nu_capture_state() == CAP_ARMED ? LED_BREATH : LED_GLOW;
    pl_leds[B_FX] = page == P_PERF ? LED_ON : nu_pfx ? LED_MID : LED_GLOW;
    pl_leds[B_SCL] = page == P_SCALE ? LED_ON : NP.scale ? LED_MID : LED_GLOW;
    pl_leds[B_ENV] = page == P_KEYS ? LED_ON : LED_GLOW;
    pl_leds[B_LFO] = page == P_LFO ? LED_ON : (NP.lfo[0].dest || NP.lfo[1].dest) ? LED_MID : LED_GLOW;
    pl_leds[B_ARP] = NP.keys == K_POLY ? LED_BREATH : NP.keys == K_MONO ? LED_ON : LED_GLOW;
    pl_leds[B_GLO] = page == P_BT || page == P_FX ? LED_ON : LED_GLOW;
    pl_leds[B_HOME] = page == P_CLOUD ? LED_ON : LED_GLOW;
    pl_leds[B_SEQ] = (page == P_LFO ? NP.lfo[lfo_sel].sync : NP.sync[sel]) ? LED_ON : LED_GLOW;
    pl_leds[B_SAVE] = save_pending ? LED_ON : LED_GLOW;
    pl_leds[B_EDIT] = edit2 ? LED_ON : LED_GLOW;
    for (i = 0; i < NKEYS; i++) pl_leds[NBTN + i] = (prev_keys & (1u << i)) || (NP.hold && held_find(i) >= 0) ? LED_ON : (i == 7 ? LED_MID : LED_OFF);
    pl_leds[NBTN + K_FREEZE] = NP.freeze ? LED_ON : ((now / 700u) & 1u) ? LED_MID : LED_GLOW;   /* (the freeze key: lit, breathing) */
}

void pl_app_frame(const pl_input_t *in, uint32_t ms)
{
    now = ms;
    NP.master = (float)in->master / 1023.0f;
    controls(in);
    prev_buttons = in->buttons;
    if (nu_wave_dirty) {
        int fresh = page == P_CATCH;
        nu_wave_build();
        if (fresh && SND.len > 256u) want_detect = 1;
        if (page == P_CATCH && SND.len > 256u && nu_capture_state() == CAP_IDLE) { page = P_CLOUD; toast("caught"); }
    }
    g_noclip();
    zones();
    g_plane(1); g_clear(C_PAPER); g_plane(0);
    g_clear(C_PAPER);
    if (page == P_CLOUD || page == P_PERF) draw_cloud();
    else if (page == P_CATCH) draw_catch();
    else if (page == P_FX) draw_fx();
    else if (page == P_LFO) draw_lfo();
    else if (page == P_KEYS) draw_keys();
    else if (page == P_SCALE) draw_scale();
    else draw_bt();
    if (page == P_PERF) draw_perform();                   /* (over the cloud page's bottom: the cloud stays seen) */
    if (now < toast_until) {
        int w = g_text_w(toast_s) + 16;
        g_fill(GW / 2 - w / 2, 100, w, 22, C_INK);
        g_text_c(toast_s, GW / 2, 106, C_PAPER);
    }
    leds();
    (void)knob_flash;
    if (save_pending && --save_pending == 0) do_save();
    if (want_detect) do_detect();   /* (two frames: "saving..." is on the screen first) */
}
