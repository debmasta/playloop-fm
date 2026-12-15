/* SPDX-License-Identifier: GPL-3.0-only
 * NUAGE FM-1: the sound. Runs in the audio interrupt (nu_engine_render, nu_engine_input); the main loop only writes
 * NP and reads back what the screen shows. */
#include "nu.h"
#include "pl_math.h"
#include "pl_port.h"
#include "pl_gfx.h"

nu_params_t NP;
nu_voices_t NV;
volatile uint32_t nu_pfx;
volatile uint8_t nu_pf_tgt[PF_N] = {15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15};
static uint32_t pfx_prev;
static float tape_semis, wob_ph, gate_g = 1.0f, crush_l, crush_r, rep_semis, hall_l, hall_r, hall_pl, hall_pr, hall_in, hall_hp;
static float repeat_head[NU_STREAMS];
static uint32_t crush_c, hall_c;
static float pfm[PF_N][4];               /* the effects' knobs this block: NP.pfp and the LFOs on them */
#define PP(e, k) (pfm[e][k])
#define PFX(b) ((fx >> (b)) & 1u)
#define TG(b, k) ((nu_pf_tgt[b] >> (k)) & 1u)                 /* effect b works on stream k */
#define PFS(b, k) (PFX(b) && TG(b, k))
#define PART(b) (PFX(b) && (nu_pf_tgt[b] & 15u) != 15u)          /* on, on some streams only */
/* 0.7: the bus effects (CRUSH GATE THROW SPACE) on some streams only: those streams' grains apart, before the filter */
static float ps_l[128] PL_POOL, ps_r[128] PL_POOL, thr_s[128] PL_POOL, hall_s[128] PL_POOL;
static float sc_l[NU_STREAMS], sc_r[NU_STREAMS], sg_g[NU_STREAMS] = {1.0f, 1.0f, 1.0f, 1.0f};
static uint32_t sc_c[NU_STREAMS];
nu_sound_t SND;
uint8_t nu_wave_lo[NU_WAVE_W], nu_wave_hi[NU_WAVE_W];
volatile uint8_t nu_wave_dirty;

static uint8_t buf[NU_BYTES] PL_POOL;    /* the sound: 16 bit (HI) or mu-law bytes (LO) */
static float ulaw_tab[256];
static float win_tab[257];               /* the grain's shape, 0..1 over its length */
static float win_shape = -1.0f;
static float SR = 44117.647f;
static uint32_t now_samples;
static float load_avg;
static pl_rng_t rng = {0x9E3779B9u};

typedef struct {
    float p, inc;                        /* where it reads (samples of the sound), how fast (negative: backwards) */
    float ph, phinc;                     /* its envelope, 0..1 */
    float gl, gr;
    uint8_t on, s, v;                    /* its stream, its voice (the key it plays for) */
    uint8_t pc;                          /* its note, C..B (12: off the scale's grid)) */
} grain_t;
static grain_t G[NU_GRAINS];

typedef struct {
    float head;                          /* 0..1, where it reads now (pos + scan + drift) */
    float wait[NU_VOICES];               /* samples to the next grain, for each key's cloud */
    float drift_v, drift_t, drift_x;     /* the wander: where it heads, its smoothed value */
    float last_pos;
} stream_rt_t;
static stream_rt_t SR_[NU_STREAMS];
static float venv[NU_VOICES];           /* the keys' envelopes */

/* ---------------------------------------------------------------- mu-law (G.711) */
static uint8_t ulaw_enc(float x)
{
    int s = (int)(x * 32767.0f), sign = 0, exp, mant;
    if (s < 0) { s = -s; sign = 0x80; }
    if (s > 32635) s = 32635;
    s += 0x84;
    for (exp = 7; exp > 0 && !(s & (0x4000 >> (7 - exp))); exp--) {}
    mant = (s >> (exp + 3)) & 0x0F;
    return (uint8_t)~(sign | (exp << 4) | mant);
}
static void ulaw_init(void)
{
    int i;
    for (i = 0; i < 256; i++) {
        int u = ~i & 0xFF, sign = u & 0x80, exp = (u >> 4) & 7, mant = u & 15;
        int s = (((mant << 3) + 0x84) << exp) - 0x84;
        ulaw_tab[i] = (float)(sign ? -s : s) / 32768.0f;
    }
}

/* ---------------------------------------------------------------- the room: Freeverb's, 16-bit lines */
#define NCOMB 4
#define NAP 2
static const uint16_t COMB_N[NCOMB] = {1116, 1188, 1277, 1356}, AP_N[NAP] = {556, 441};
static int16_t comb_l[1116 + 1188 + 1277 + 1356] PL_POOL, comb_r[1116 + 1188 + 1277 + 1356 + 4 * 23] PL_POOL;
static int16_t ap_l[556 + 441] PL_POOL, ap_r[556 + 441 + 2 * 23] PL_POOL;
static uint16_t ci_l[NCOMB], ci_r[NCOMB], ai_l[NAP], ai_r[NAP];
static float cf_l[NCOMB], cf_r[NCOMB];
static float verb_damp_sm;

static inline float s16f(int16_t v) { return (float)v * (1.0f / 8192.0f); }
static inline int16_t f16(float x) { x *= 8192.0f; return (int16_t)(x > 32767.0f ? 32767 : x < -32767.0f ? -32767 : (int)x); }

static void room_run(float in, float *ol, float *or_, float fb, float damp)
{
    int k;
    float sl = 0.0f, sr = 0.0f;
    int16_t *bl = comb_l, *br = comb_r;
    for (k = 0; k < NCOMB; k++) {
        uint16_t nl = COMB_N[k], nr = (uint16_t)(COMB_N[k] + 23u);
        float yl = s16f(bl[ci_l[k]]), yr = s16f(br[ci_r[k]]);
        cf_l[k] = yl * (1.0f - damp) + cf_l[k] * damp;
        cf_r[k] = yr * (1.0f - damp) + cf_r[k] * damp;
        bl[ci_l[k]] = f16(in + cf_l[k] * fb);
        br[ci_r[k]] = f16(in + cf_r[k] * fb);
        if (++ci_l[k] >= nl) ci_l[k] = 0;
        if (++ci_r[k] >= nr) ci_r[k] = 0;
        sl += yl; sr += yr;
        bl += nl; br += nr;
    }
    {
        int16_t *al = ap_l, *ar = ap_r;
        for (k = 0; k < NAP; k++) {
            uint16_t nl = AP_N[k], nr = (uint16_t)(AP_N[k] + 23u);
            float bl2 = s16f(al[ai_l[k]]), br2 = s16f(ar[ai_r[k]]);
            float ol2 = -sl + bl2, or2 = -sr + br2;
            al[ai_l[k]] = f16(sl + bl2 * 0.5f);
            ar[ai_r[k]] = f16(sr + br2 * 0.5f);
            if (++ai_l[k] >= nl) ai_l[k] = 0;
            if (++ai_r[k] >= nr) ai_r[k] = 0;
            sl = ol2; sr = or2;
            al += nl; ar += nr;
        }
    }
    *ol = sl; *or_ = sr;
}

/* ---------------------------------------------------------------- the sound */
static inline float snd_at(uint32_t i)
{
    if (SND.q == Q_HI) return (float)((const int16_t *)buf)[i] * (1.0f / 32768.0f);
    return ulaw_tab[buf[i]];
}
static inline float snd_read(float p, uint32_t len)   /* p in [0, len): linear between two */
{
    uint32_t i = (uint32_t)(int32_t)p, j = i + 1u >= len ? 0u : i + 1u;
    float f = p - (float)(int32_t)i;
    float a = snd_at(i);
    return a + (snd_at(j) - a) * f;
}

static void win_build(float shape)
{
    int i;
    float att = pl_lerpf(0.5f, 0.03f, shape), dec = pl_lerpf(1.0f, 7.0f, shape);
    for (i = 0; i <= 256; i++) {
        float x = (float)i / 256.0f, h = 0.5f - 0.5f * pl_cosf(x * PL_TWO_PI), p;
        if (x < att) p = 0.5f - 0.5f * pl_cosf(x / att * PL_PI);
        else p = pl_expf(-dec * (x - att) / (1.0f - att)) * (1.0f - (x - att) / (1.0f - att) * 0.2f);
        if (x > 0.97f) p *= (1.0f - x) / 0.03f;             /* (no click at the end) */
        win_tab[i] = pl_lerpf(h, p, shape);
    }
    win_shape = shape;
}

void nu_engine_init(float sr)
{
    int i;
    SR = sr;
    ulaw_init();
    win_build(0.0f);
    pl_memset(G, 0, sizeof G);
    for (i = 0; i < NU_STREAMS; i++) {
        nu_stream_t *s = &NP.st[i];
        s->pos = 0.12f + 0.25f * (float)i;
        s->spray = 0.05f + 0.05f * (float)i;
        s->size = 0.45f;
        s->dens = 0.45f;
        s->pitch = i == 1 ? 12 : i == 3 ? -12 : 0;
        s->scan = 0.0f;
        s->pan = 0.5f;
        s->level = i < 2 ? 0.8f : 0.0f;
        s->rev = 0.0f;
        s->drift = 0.2f;
        s->on = 1;
        SR_[i].head = SR_[i].last_pos = s->pos;
    }
    NP.shape = 0.0f;
    NP.room = 0.3f;
    NP.master = 0.7f;
    NP.monitor = 1.0f;
    NP.running = 1;
    NP.filter = 0.0f; NP.reso = 0.2f;
    NP.dtime = 0.75f; NP.dfb = 0.35f; NP.dmix = 0.0f; NP.dtone = 0.6f;
    NP.bpm = 120.0f;
    NP.attack = 0.27f; NP.release = 0.55f;   /* (~10 ms, ~0.4 s: as 0.1 had them) */
    NP.keys = K_TRANSPOSE;
    for (i = 0; i < NU_LFOS; i++) {
        NP.lfo[i].rate = i ? 0.55f : 0.3f; NP.lfo[i].depth = 0.3f;
        NP.lfo[i].shape = i ? NLS_DRIFT : NLS_SINE; NP.lfo[i].dest = LD_OFF; NP.lfo[i].target = 4;
    }
    NV.gate[0] = 1;
    NP.tune = 0.0f; NP.det_note = 0.0f; NP.scatter = 0.0f; NP.scale = 0; NP.key = 0; NP.keymap = 0;
    nu_pf_defaults();
    SND.rate = 32000;
    SND.q = Q_LO;
    SND.gain = 1.0f;
}

/* a stream as this block plays it: its knobs and the LFOs on them */
typedef struct {
    float spray, size, dens, pitch_f, pan, level, rev, pos_off;
    float pitch_post;                    /* semitones after the scale (TAPE, OCT, REPEAT's ramp: glides, not steps) */
    float detune;                        /* SWARM: semitones of random pitch, after the scale */
    float pspread;                       /* SCATTER: semitones of random pitch, before the scale */
    float dur_s;                         /* REPEAT: the grain's length, seconds (0: SIZE's) */
    float sync_div;                      /* samples between two grains on the beat (0: free) */
} eff_t;

static float size_s(float u) { return 0.008f * pl_powf(125.0f, u); }   /* 8 ms .. 1 s */
static float dens_hz(float u) { return 0.5f * pl_powf(160.0f, u); }    /* 0.5 .. 80 a second */

/* ---------------------------------------------------------------- scales */
static const uint16_t SCALE_MASK[NU_SCALES] = {
    0xFFF,                                                   /* CHROMA */
    0xAB5, 0x5AD, 0x9AD, 0xAAD, 0x6AD, 0x5AB, 0xAD5, 0x6B5,  /* MAJOR MINOR HARM MIN MEL MIN DORIAN PHRYGIAN LYDIAN MIXOLYD */
    0x295, 0x4A9, 0x5B3, 0x4E9, 0x4A3, 0x555, 0x081, 0x001,  /* PENTA PENTA MIN HIJAZ BLUES IN SEN WHOLE FIFTHS OCTAVES */
};
static const char *const SCALE_NAMES[NU_SCALES] = {"CHROMA", "MAJOR", "MINOR", "HARM MIN", "MEL MIN", "DORIAN", "PHRYGIAN",
    "LYDIAN", "MIXOLYD", "PENTA", "PENTA MIN", "HIJAZ", "BLUES", "IN SEN", "WHOLE", "FIFTHS", "OCTAVES"};
const char *nu_scale_name(int i) { return SCALE_NAMES[pl_clampi(i, 0, NU_SCALES - 1)]; }
uint16_t nu_scale_mask(int i) { return SCALE_MASK[pl_clampi(i, 0, NU_SCALES - 1)]; }

static int fdiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
/* n semitones from C onto the scale: the nearest of its notes (the lower on a tie) */
static int scale_quant(int n, uint16_t m, int key)
{
    int r = n - key, o = fdiv(r, 12), pc = r - 12 * o, d;
    for (d = 0; d < 7; d++) {
        if (m & (1u << ((pc - d + 12) % 12))) return n - d;
        if (m & (1u << ((pc + d) % 12))) return n + d;
    }
    return n;
}
/* from a note on the scale, k of its degrees up (or down) */
static int scale_step(int n, int k, uint16_t m)
{
    int key = NP.key;
    while (k > 0) { n++; if (m & (1u << (((n - key) % 12 + 12) % 12))) k--; }
    while (k < 0) { n--; if (m & (1u << (((n - key) % 12 + 12) % 12))) k++; }
    return n;
}
int nu_scale_degree(int d)
{
    uint16_t m = nu_scale_mask(NP.scale);
    return scale_step(NP.key, d, m);
}
static int scale_size(uint16_t m) { int c = 0; while (m) { c += m & 1u; m >>= 1; } return c; }

static void grain_spawn(const eff_t *p, int s, int v, float head, uint32_t len, float norm)
{
    grain_t *g = 0;
    int i;
    float semis, rate, start, pn, dur;
    for (i = 0; i < NU_GRAINS; i++) if (!G[i].on) { g = &G[i]; break; }
    if (!g) return;                                  /* all busy: skip this one */
    dur = (p->dur_s > 0.0f ? p->dur_s : size_s(p->size)) * SR;
    if (dur < 32.0f) dur = 32.0f;
    semis = p->pitch_f + (float)NV.note[v];
    if (p->pspread > 0.0f) semis += (pl_rng_unit(&rng) * 2.0f - 1.0f) * p->pspread;
    g->pc = 12;
    if (NP.scale || NP.scatter > 0.0f) {                 /* onto the scale's notes, and maybe a few of its degrees off */
        uint16_t m = SCALE_MASK[NP.scale < NU_SCALES ? NP.scale : 0];
        int n = (int)pl_floorf(semis + 0.5f), reach = (int)(NP.scatter * (float)(2 * scale_size(m)) + 0.5f);
        n = scale_quant(n, m, NP.key);
        if (reach > 0) n = scale_step(n, (int)(pl_rng_unit(&rng) * (float)(2 * reach + 1)) - reach, m);
        semis = (float)n;
        g->pc = (uint8_t)(((n % 12) + 12) % 12);
    } else semis += (pl_rng_unit(&rng) - 0.5f) * p->spray * 0.6f;   /* (a little detune with the spray) */
    semis += NP.tune + p->pitch_post + (p->detune > 0.0f ? (pl_rng_unit(&rng) * 2.0f - 1.0f) * p->detune : 0.0f);
    rate = (float)SND.rate / SR * pl_exp2f(semis / 12.0f);
    start = head + (pl_rng_unit(&rng) - 0.5f) * p->spray;
    start = pl_wrap01(start) * (float)len;
    g->inc = pl_rng_unit(&rng) < p->rev ? -rate : rate;
    g->p = start;
    g->ph = 0.0f;
    g->phinc = 1.0f / dur;
    pn = 0.5f + (pl_rng_unit(&rng) - 0.5f) * p->pan;    /* 0 left .. 1 right */
    {
        float over = (p->sync_div > 0.0f ? SR / p->sync_div : dens_hz(p->dens)) * size_s(p->size);
        float a = p->level * norm / (over > 1.0f ? pl_powf(over, 0.5f) : 1.0f);
        g->gl = a * pl_fsin01((1.0f - pn) * 0.25f);
        g->gr = a * pl_fsin01(pn * 0.25f);
    }
    g->s = (uint8_t)s;
    g->v = (uint8_t)v;
    g->on = 1;
}

void nu_engine_input(const float *l, const float *r, int n);

static float mon_l[256], mon_r[256];
static int mon_n;

/* ---------------------------------------------------------------- the clock */
/* the beat runs on its own at NP.bpm; a MIDI clock (USB, the jack, Bluetooth) takes it over: its tempo from the
 * pulses' spacing, its place pulled gently onto theirs, a START sets it to zero. */
#define CLK_Q 32
static volatile uint32_t clk_q_at[CLK_Q];
static volatile uint8_t clk_q_st[CLK_Q];
static volatile uint32_t clk_w, clk_r;
/* the beat in quarter notes: whole ones and the fraction apart (no doubles on this chip); read modulo 3072,
 * which every division divides (16 bars, the triplets) */
static uint32_t beat_i;
static float beat_f;
static void beat_add(float x)
{
    beat_f += x;
    while (beat_f >= 1.0f) { beat_f -= 1.0f; beat_i++; }
    while (beat_f < 0.0f) { beat_f += 1.0f; beat_i--; }
}
static float beat_get(void) { return (float)(beat_i % 3072u) + beat_f; }
static float clk_spp;                    /* samples a pulse (24 a beat), measured */
static uint32_t clk_last_at, clk_until, clk_pulses;
static uint8_t clk_started;

void nu_clock_in(uint8_t st, uint32_t at)
{
    uint32_t w = clk_w;
    if (w - clk_r >= CLK_Q) return;
    clk_q_at[w % CLK_Q] = at;
    clk_q_st[w % CLK_Q] = st;
    clk_w = w + 1u;
}
int nu_clock_ext(void) { return (int32_t)(clk_until - now_samples) > 0; }
static float spb_now(void) { return nu_clock_ext() && clk_spp > 0.0f ? clk_spp * 24.0f : SR * 60.0f / pl_clampf(NP.bpm, 40.0f, 240.0f); }
float nu_clock_bpm(void) { return SR * 60.0f / spb_now(); }
float nu_clock_beat(void) { return beat_get(); }

static void clock_events(void)
{
    while (clk_r != clk_w) {
        uint32_t at = clk_q_at[clk_r % CLK_Q];
        uint8_t st = clk_q_st[clk_r % CLK_Q];
        clk_r++;
        if (st == 0xFA) {                                /* START: the beat is 0 there */
            clk_pulses = 0; clk_started = 1;
            beat_i = 0; beat_f = 0.0f;
            beat_add((float)(int32_t)(now_samples - at) / spb_now());
        } else if (st == 0xF8) {
            uint32_t d = at - clk_last_at;
            if (d > 0u && (float)d < SR * 0.1f) clk_spp = clk_spp > 0.0f && nu_clock_ext() ? clk_spp + ((float)d - clk_spp) * 0.08f : (float)d;
            clk_last_at = at;
            clk_until = now_samples + (uint32_t)(SR * 0.5f);
            clk_pulses++;
            if (clk_started) {                           /* where the pulses say we are, against where we are */
                /* (whole beats apart; the fraction, and the beat's count as the pulses give it) */
                float back = (float)(int32_t)(now_samples - at) / spb_now();
                int32_t wi = (int32_t)(clk_pulses / 24u) - (int32_t)beat_i;
                float e = (float)wi + (float)(clk_pulses % 24u) / 24.0f - (beat_f - back);
                if (e > 0.25f || e < -0.25f) beat_add(e); else beat_add(e * 0.06f);
            }
        }
    }
}

/* ---------------------------------------------------------------- the divisions */
static const float SYNC_BEATS[11] = {4.0f, 2.0f, 1.0f, 2.0f / 3.0f, 0.5f, 1.0f / 3.0f, 0.25f, 1.0f / 6.0f, 0.125f, 1.0f / 12.0f, 0.0625f};
static const char *const SYNC_NAMES[11] = {"1/1", "1/2", "1/4", "1/4T", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/32T", "1/64"};
static int sync_idx(float dens) { return pl_clampi((int)(dens * 10.0f + 0.5f), 0, 10); }
const char *nu_sync_name(float dens) { return SYNC_NAMES[sync_idx(dens)]; }

static const float LFO_BEATS[10] = {16.0f, 8.0f, 4.0f, 2.0f, 1.0f, 2.0f / 3.0f, 0.5f, 1.0f / 3.0f, 0.25f, 0.125f};
static const char *const LFO_NAMES[10] = {"4 BARS", "2 BARS", "1 BAR", "1/2", "1/4", "1/4T", "1/8", "1/8T", "1/16", "1/32"};
static int lfo_idx(float r) { return pl_clampi((int)(r * 9.0f + 0.5f), 0, 9); }
static float lfo_hz(float r) { return 0.02f * pl_powf(1000.0f, r); }
const char *nu_lfo_rate_name(const nu_lfo_t *o, char *b, int cap)
{
    float hz = lfo_hz(o->rate);
    if (o->sync) return LFO_NAMES[lfo_idx(o->rate)];
    if (hz < 1.0f) g_fmt(b, cap, "%d.%02d HZ", (int)hz, (int)(hz * 100.0f) % 100);
    else g_fmt(b, cap, "%d.%d HZ", (int)hz, (int)(hz * 10.0f) % 10);
    return b;
}

/* the delay's times: a few milliseconds (combs, flangers), then the beat's divisions */
#define DL_N 8192                        /* a side, at half the rate: ~0.37 s */
#define DT_N 14
static const float DT_MS[DT_N] = {5, 10, 20, 40, 80, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static const float DT_BEATS[DT_N] = {0, 0, 0, 0, 0, 0.125f, 1.0f / 6.0f, 0.25f, 1.0f / 3.0f, 0.375f, 0.5f, 2.0f / 3.0f, 0.75f, 1.0f};
static const char *const DT_NAMES[DT_N] = {"5 MS", "10 MS", "20 MS", "40 MS", "80 MS", "1/32", "1/16T", "1/16", "1/8T", "1/16D", "1/8", "1/4T", "1/8D", "1/4"};
static float dl_max_s(void) { return (float)(DL_N - 4) * 2.0f / SR; }
static float delay_secs(float t, int *clipped)
{
    int k = pl_clampi((int)(t * (float)(DT_N - 1) + 0.5f), 0, DT_N - 1);
    float sec = DT_MS[k] > 0.0f ? DT_MS[k] * 0.001f : DT_BEATS[k] * spb_now() / SR;
    *clipped = sec > dl_max_s();
    return *clipped ? dl_max_s() : sec;
}
const char *nu_delay_name(char *b, int cap)
{
    int k = pl_clampi((int)(NP.dtime * (float)(DT_N - 1) + 0.5f), 0, DT_N - 1), c;
    float sec = delay_secs(NP.dtime, &c);
    if (c) g_fmt(b, cap, "%s>%dMS", DT_NAMES[k], (int)(sec * 1000.0f));
    else g_fmt(b, cap, "%s", DT_NAMES[k]);
    return b;
}

/* ---------------------------------------------------------------- the performance effects' knobs */
static const float REP_BEATS[7] = {1.0f, 0.5f, 1.0f / 3.0f, 0.25f, 1.0f / 6.0f, 0.125f, 0.0625f};
static const char *const REP_NAMES[7] = {"1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/64"};
static int rep_idx(float u) { return pl_clampi((int)(u * 6.0f + 0.5f), 0, 6); }
static const float PF_DEF[PF_N][4] = {
    {0, 0, 0, 0},                 /* FREEZE */
    {0.5f, 0.9f, 0.5f, 0.0f},     /* REPEAT: rate 1/16, length, pitch (middle: none), spray */
    {0.5f, 0, 0, 0},              /* BACK: speed (middle: as it is) */
    {0.35f, 0.6f, 0.2f, 0.3f},    /* TAPE: time, depth, wow, spin-up */
    {0, 0, 0, 0}, {0, 0, 0, 0},   /* OCT + / OCT - */
    {0.5f, 0.7f, 0.3f, 0.3f},     /* CHAOS: pitch, spray, backwards, more */
    {0.6f, 0.6f, 0.3f, 0.8f},     /* SWARM: density, small, detune, width */
    {0.4f, 0.3f, 0.2f, 1.0f},     /* CRUSH: bits, rate, drive, mix */
    {0.6f, 0.5f, 1.0f, 0.3f},     /* GATE: rate 1/16, duty, depth, smooth */
    {0.92f, 0.8f, 0.5f, 1.0f},    /* THROW: time 1/8D, feedback, tone, send */
    {0.7f, 0.6f, 0.6f, 0.4f},     /* SPACE: decay, dark, mix, low cut */
};
void nu_pf_defaults(void) { pl_memcpy(NP.pfp, PF_DEF, sizeof NP.pfp); }
static float tape_t(void) { return 0.1f + 2.9f * PP(PF_TAPE, 0) * PP(PF_TAPE, 0); }

const char *nu_pf_param(int e, int k, char *b, int cap)
{
    float u;
    if (e < 0 || e >= PF_N || k < 0 || k > 3) return 0;
    u = NP.pfp[e][k];
#define PCT(nm) do { g_fmt(b, cap, "%d", (int)(u * 100.0f + 0.5f)); return nm; } while (0)
    switch (e) {
    case PF_REPEAT:
        if (k == 0) { g_fmt(b, cap, "%s", REP_NAMES[rep_idx(u)]); return "RATE"; }
        if (k == 1) { g_fmt(b, cap, "%d%%", (int)(20.0f + 80.0f * u)); return "LENGTH"; }
        if (k == 2) { g_fmt(b, cap, "%+d", (int)pl_floorf((u - 0.5f) * 24.0f + 0.5f)); return "PITCH"; }
        PCT("SPRAY");
    case PF_REVERSE:
        if (k == 0) { float sp = pl_exp2f((u - 0.5f) * 2.0f); g_fmt(b, cap, "%d.%dx", (int)sp, (int)(sp * 10.0f) % 10); return "SPEED"; }
        return 0;
    case PF_TAPE:
        if (k == 0) { float t = tape_t(); g_fmt(b, cap, "%d.%dS", (int)t, (int)(t * 10.0f) % 10); return "TIME"; }
        if (k == 1) { g_fmt(b, cap, "-%d", (int)(6.0f + 42.0f * u)); return "DEPTH"; }
        if (k == 2) PCT("WOW");
        { float t = 1.5f * u; g_fmt(b, cap, "%d.%dS", (int)t, (int)(t * 10.0f) % 10); return "SPIN UP"; }
    case PF_SCATTER:
        if (k == 0) { g_fmt(b, cap, "%d", (int)(24.0f * u + 0.5f)); return "PITCH"; }
        if (k == 1) PCT("SPRAY");
        if (k == 2) PCT("BACK");
        PCT("MORE");
    case PF_SWARM:
        if (k == 0) PCT("DENSE");
        if (k == 1) PCT("SMALL");
        if (k == 2) PCT("DETUNE");
        PCT("WIDTH");
    case PF_CRUSH:
        if (k == 0) { g_fmt(b, cap, "%d BIT", (int)(16.0f - 14.0f * u + 0.5f)); return "BITS"; }
        if (k == 1) { g_fmt(b, cap, "/%d", 1 + (int)(39.0f * u * u)); return "RATE"; }
        if (k == 2) PCT("DRIVE");
        PCT("MIX");
    case PF_GATE:
        if (k == 0) { g_fmt(b, cap, "%s", REP_NAMES[rep_idx(u)]); return "RATE"; }
        if (k == 1) { g_fmt(b, cap, "%d%%", (int)(10.0f + 80.0f * u)); return "DUTY"; }
        if (k == 2) PCT("DEPTH");
        PCT("SMOOTH");
    case PF_THROW:
        if (k == 0) { int i = pl_clampi((int)(u * (float)(DT_N - 1) + 0.5f), 0, DT_N - 1); g_fmt(b, cap, "%s", DT_NAMES[i]); return "TIME"; }
        if (k == 1) PCT("FEEDBK");
        if (k == 2) PCT("TONE");
        PCT("SEND");
    case PF_SPACE:
        if (k == 0) PCT("DECAY");
        if (k == 1) PCT("DARK");
        if (k == 2) PCT("MIX");
        { g_fmt(b, cap, "%dHZ", (int)(40.0f * pl_powf(20.0f, u))); return "LOW CUT"; }
    default: return 0;
    }
#undef PCT
}

/* ---------------------------------------------------------------- the LFOs */
typedef struct { float ph, v, sm, a, b; } lfo_rt_t;
static lfo_rt_t LR[NU_LFOS];

static void lfo_run(int n)
{
    int i;
    for (i = 0; i < NU_LFOS; i++) {
        const nu_lfo_t *o = &NP.lfo[i];
        lfo_rt_t *q = &LR[i];
        float ph, v;
        int wrapped;
        if (o->sync) { float x = beat_get() / LFO_BEATS[lfo_idx(o->rate)]; ph = x - pl_floorf(x); }
        else ph = pl_wrap01(q->ph + lfo_hz(o->rate) * (float)n / SR);
        ph = pl_wrap01(ph);
        wrapped = ph < q->ph;
        q->ph = ph;
        if (wrapped) { q->a = q->b; q->b = pl_rng_unit(&rng) * 2.0f - 1.0f; }
        switch (o->shape) {
        case NLS_TRI: v = 1.0f - 4.0f * pl_absf(ph - 0.5f); v = -v; break;
        case NLS_SAW: v = 2.0f * ph - 1.0f; break;
        case NLS_RAMP: v = 1.0f - 2.0f * ph; break;
        case NLS_SQUARE: v = ph < 0.5f ? 1.0f : -1.0f; break;
        case NLS_SH: v = q->b; break;
        case NLS_DRIFT: { float t = 0.5f - 0.5f * pl_fsin01(pl_wrap01(ph * 0.5f + 0.25f)); v = q->a + (q->b - q->a) * t; } break;
        default: v = pl_fsin01(ph); break;
        }
        q->sm += (v - q->sm) * 0.6f;                     /* (the steps: no clicks) */
        q->v = q->sm;
    }
}
float nu_lfo_value(int i) { return LR[i].v; }

/* ---------------------------------------------------------------- the filter, the delay */
typedef struct { float ic1, ic2; } svf_t;
static svf_t FL, FR;
static float filt_c;                     /* the knob's, smoothed */
static int16_t dly_l[DL_N] PL_POOL, dly_r[DL_N] PL_POOL;
static uint32_t dly_w;
static float dly_d, dly_tl, dly_tr, dly_inl, dly_inr, dly_yl, dly_yr, dly_pl, dly_pr;
static uint8_t dly_odd;

static inline float dly_read(const int16_t *b, float pos)
{
    int32_t i = (int32_t)pos;
    float f = pos - (float)i, a, c;
    a = s16f(b[(uint32_t)i & (DL_N - 1)]);
    c = s16f(b[(uint32_t)(i + 1) & (DL_N - 1)]);
    return a + (c - a) * f;
}

/* ---------------------------------------------------------------- the render */
/* one grain's samples this block into l / r -> 0 when it ended */
static inline void grain_run(grain_t *g, float *l, float *r, int n, uint32_t len, const float *e0, const float *e1)
{
    float p, ph, inc, phinc, gl, gr, flen, ea, ed;
    int i;
    ea = e0[g->v]; ed = (e1[g->v] - ea) / (float)n;
    if (ea <= 0.0f && e1[g->v] <= 0.0f) { g->on = 0; return; }   /* its key let go, its sound gone */
    p = g->p; ph = g->ph; inc = g->inc; phinc = g->phinc; gl = g->gl; gr = g->gr; flen = (float)len;
    for (i = 0; i < n; i++) {
        float x = ph * 256.0f, w, s;
        int xi = (int)x;
        w = (win_tab[xi] + (win_tab[xi + 1] - win_tab[xi]) * (x - (float)xi)) * ea;
        ea += ed;
        s = snd_read(p, len) * w;
        l[i] += s * gl;
        r[i] += s * gr;
        p += inc;
        if (p >= flen) p -= flen;
        else if (p < 0.0f) p += flen;
        ph += phinc;
        if (ph >= 1.0f) { g->on = 0; break; }
    }
    g->p = p; g->ph = ph;
}

static float env_coef(float secs, int n) { return 1.0f - pl_expf(-(float)n / (secs * SR)); }

void nu_engine_render(float *l, float *r, int n)
{
    int i, k, v;
    uint32_t len = SND.len;
    float room, fb, damp = 0.25f, wet;
    float mg = NP.master * NP.master * 1.8f * SND.gain;
    float spb, b0, b1, mod[LD_N][NU_STREAMS + 1];
    float e0[NU_VOICES], e1[NU_VOICES], nsound = 0.0f, norm;
    float fc, rs, dtime_s, dfb, dmix, dtone;
    eff_t E[NU_STREAMS];
    uint32_t bm_c, bm_g, bm_t, bm_h, bm_any;    /* the bus effects on some streams only (bit k: stream k) */
    if (n > 128) {                              /* (the streams' own buses hold 128 frames, the FM-1's half buffer) */
        nu_engine_render(l, r, 128);
        nu_engine_render(l + 128, r + 128, n - 128);
        return;
    }
    if (NP.shape != win_shape) win_build(NP.shape);
    for (i = 0; i < n; i++) { l[i] = 0.0f; r[i] = 0.0f; }

    /* the clock, the LFOs: what they add this block */
    clock_events();
    spb = spb_now();
    b0 = beat_get();
    beat_add((float)n / spb);
    b1 = beat_get();
    if (b1 < b0) b1 += 3072.0f;
    lfo_run(n);
    {   /* the effects' knobs, with what the LFOs add (LD_FX) */
        int a, c;
        for (a = 0; a < PF_N; a++) for (c = 0; c < 4; c++) pfm[a][c] = NP.pfp[a][c];
        for (k = 0; k < NU_LFOS; k++) {
            const nu_lfo_t *o = &NP.lfo[k];
            if (o->dest == LD_FX && o->depth != 0.0f && o->target < PF_N * 4) {
                float *u = &pfm[o->target >> 2][o->target & 3];
                *u = pl_clampf(*u + LR[k].v * o->depth * 0.5f, 0.0f, 1.0f);
            }
        }
    }
    {   /* the performance effects: what changes as one comes on (the live grains too), the tape's slide */
        uint32_t fx = nu_pfx, on = fx & ~pfx_prev, kk;
        float bsp = pl_exp2f((PP(PF_REVERSE, 0) - 0.5f) * 2.0f);
        for (kk = 0; kk < NU_GRAINS; kk++) {
            grain_t *g = &G[kk];
            if (!g->on) continue;
            if (((on >> PF_REVERSE) & 1u) && TG(PF_REVERSE, g->s)) g->inc = -pl_absf(g->inc) * bsp;
            if (((on >> PF_OCTUP) & 1u) && TG(PF_OCTUP, g->s)) g->inc *= 2.0f;
            if (((on >> PF_OCTDN) & 1u) && TG(PF_OCTDN, g->s)) g->inc *= 0.5f;
        }
        {   /* TAPE: down to its depth in its time; let go: back up in the spin-up's (0: at once) */
            float was = tape_semis, k2, target = PFX(PF_TAPE) ? -(6.0f + 42.0f * PP(PF_TAPE, 1)) : 0.0f;
            float t = PFX(PF_TAPE) ? tape_t() : 0.02f + 1.5f * PP(PF_TAPE, 3);
            tape_semis += (target - tape_semis) * pl_minf(1.0f, (float)n / (SR * t * 0.35f));
            if (!PFX(PF_TAPE) && pl_absf(tape_semis) < 0.02f) tape_semis = 0.0f;
            k2 = pl_exp2f((tape_semis - was) / 12.0f);
            if (k2 != 1.0f) for (kk = 0; kk < NU_GRAINS; kk++) if (G[kk].on && TG(PF_TAPE, G[kk].s)) G[kk].inc *= k2;
        }
        if ((on >> PF_REPEAT) & 1u) {
            for (kk = 0; kk < NU_STREAMS; kk++) repeat_head[kk] = pl_wrap01(SR_[kk].head + SR_[kk].drift_x);
            rep_semis = 0.0f;
        }
        wob_ph = pl_wrap01(wob_ph + 5.5f * (float)n / SR);
        pfx_prev = fx;
        bm_c = PART(PF_CRUSH) ? nu_pf_tgt[PF_CRUSH] & 15u : 0u;
        bm_g = PART(PF_GATE) ? nu_pf_tgt[PF_GATE] & 15u : 0u;
        bm_t = PART(PF_THROW) ? nu_pf_tgt[PF_THROW] & 15u : 0u;
        bm_h = PART(PF_SPACE) ? nu_pf_tgt[PF_SPACE] & 15u : 0u;
        bm_any = bm_c | bm_g | bm_t | bm_h;
        if (bm_t) for (i = 0; i < n; i++) thr_s[i] = 0.0f;
        if (bm_h) for (i = 0; i < n; i++) hall_s[i] = 0.0f;
    }
    pl_memset(mod, 0, sizeof mod);
    for (k = 0; k < NU_LFOS; k++) {
        const nu_lfo_t *o = &NP.lfo[k];
        float x = LR[k].v * o->depth;
        if (o->dest == LD_OFF || o->dest >= LD_FX || o->depth == 0.0f) continue;
        if (o->dest < LD_FILTER) {
            if (o->target >= NU_STREAMS) { for (i = 0; i < NU_STREAMS; i++) mod[o->dest][i] += x; }
            else mod[o->dest][o->target] += x;
        } else mod[o->dest][NU_STREAMS] += x;
    }

    /* the keys' envelopes */
    {
        float ca = env_coef(0.001f * pl_powf(4000.0f, NP.attack) * 0.35f, n), cr = env_coef(0.01f * pl_powf(800.0f, NP.release) * 0.35f, n);
        for (v = 0; v < NU_VOICES; v++) {
            float t = NV.gate[v] && NP.running ? 1.0f : 0.0f;
            e0[v] = venv[v];
            venv[v] += (t - venv[v]) * (t > venv[v] ? ca : cr);
            if (t == 0.0f && venv[v] < 0.0005f) venv[v] = 0.0f;
            e1[v] = venv[v];
            if (t > 0.0f || venv[v] > 0.0f) nsound += 1.0f;
        }
        norm = nsound > 1.0f ? 1.0f / pl_powf(nsound, 0.5f) : 1.0f;
    }

    if (len > 64u && SND.gain > 0.0f) {
        /* the streams: their heads move, grains start */
        for (k = 0; k < NU_STREAMS; k++) {
            const nu_stream_t *p = &NP.st[k];
            stream_rt_t *q = &SR_[k];
            eff_t *e = &E[k];
            uint32_t fx = nu_pfx;
            int frz = NP.freeze || PFS(PF_FREEZE, k);
            float sc = frz ? 0.0f : p->scan * p->scan * p->scan * 0.25f;   /* sounds a second */
            e->spray = pl_clampf(p->spray + mod[LD_SPRAY][k] * 0.5f, 0.0f, 1.0f);
            e->size = pl_clampf(p->size + mod[LD_SIZE][k] * 0.5f, 0.0f, 1.0f);
            e->dens = pl_clampf(p->dens + mod[LD_DENS][k] * 0.5f, 0.0f, 1.0f);
            e->pitch_f = (float)p->pitch + mod[LD_PITCH][k] * 12.0f;
            e->pan = pl_clampf(p->pan + mod[LD_WIDTH][k] * 0.5f, 0.0f, 1.0f);
            e->level = pl_clampf(p->level * (1.0f + mod[LD_LEVEL][k]), 0.0f, 1.0f);
            e->rev = p->rev;
            e->pos_off = mod[LD_POS][k] * 0.5f;
            e->sync_div = NP.sync[k] ? SYNC_BEATS[sync_idx(e->dens)] * spb : 0.0f;
            {
                e->pitch_post = (TG(PF_TAPE, k) ? tape_semis : 0.0f) + (PFS(PF_OCTUP, k) ? 12.0f : 0.0f) - (PFS(PF_OCTDN, k) ? 12.0f : 0.0f)
                              + (PFS(PF_TAPE, k) ? pl_fsin01(wob_ph) * PP(PF_TAPE, 2) * 0.8f : 0.0f)
                              + (PFS(PF_REPEAT, k) ? rep_semis : 0.0f)
                              + (PFS(PF_REVERSE, k) ? 12.0f * (PP(PF_REVERSE, 0) - 0.5f) * 2.0f : 0.0f);
                e->pspread = PFS(PF_SCATTER, k) ? 24.0f * PP(PF_SCATTER, 0) : 0.0f;
                e->detune = PFS(PF_SWARM, k) ? PP(PF_SWARM, 2) * 0.6f : 0.0f;
                e->dur_s = PFS(PF_REPEAT, k) ? REP_BEATS[rep_idx(PP(PF_REPEAT, 0))] * spb / SR * (0.2f + 0.8f * PP(PF_REPEAT, 1)) : 0.0f;
                if (PFS(PF_SCATTER, k)) {
                    e->spray = pl_maxf(e->spray, PP(PF_SCATTER, 1));
                    e->rev = pl_maxf(e->rev, PP(PF_SCATTER, 2));
                    e->dens = pl_minf(1.0f, e->dens + 0.4f * PP(PF_SCATTER, 3));
                }
                if (PFS(PF_SWARM, k)) {
                    e->dens = pl_minf(1.0f, e->dens + 0.1f + 0.5f * PP(PF_SWARM, 0));
                    e->size *= 1.0f - 0.85f * PP(PF_SWARM, 1);
                    e->pan = pl_maxf(e->pan, PP(PF_SWARM, 3));
                }
                if (PFS(PF_REVERSE, k)) e->rev = 1.0f;
            }
            if (!frz && p->drift > 0.0f) {         /* the wander: a new aim now and then, followed slowly */
                q->drift_t -= (float)n;
                if (q->drift_t <= 0.0f) {
                    q->drift_v = (pl_rng_unit(&rng) - 0.5f) * p->drift * 0.5f;
                    q->drift_t = SR * (0.3f + 2.0f * pl_rng_unit(&rng));
                }
                q->drift_x += (q->drift_v - q->drift_x) * (float)n / (SR * 0.8f);
            }
            if (p->pos != q->last_pos) { q->head = p->pos; q->last_pos = p->pos; }   /* (the knob: the head jumps there) */
            else if (sc != 0.0f) q->head = pl_wrap01(q->head + sc * (float)n / SR);
            {
                float h = pl_wrap01(q->head + q->drift_x + e->pos_off);
                int rep = (int)PFS(PF_REPEAT, k);
                if (!p->on || e->level <= 0.0f) continue;
                if (rep) h = repeat_head[k];
                for (v = 0; v < NU_VOICES; v++) {
                    if (!(NV.gate[v] && NP.running) && e1[v] <= 0.0f) { q->wait[v] = 0.0f; continue; }
                    if (rep) {                           /* REPEAT: the same slice again at its rate, its pitch stepping */
                        float d = REP_BEATS[rep_idx(PP(PF_REPEAT, 0))];
                        if ((int)pl_floorf(b1 / d) != (int)pl_floorf(b0 / d)) {
                            float hh = pl_wrap01(h + (pl_rng_unit(&rng) - 0.5f) * PP(PF_REPEAT, 3) * 0.1f);
                            grain_spawn(e, k, v, hh, len, norm);
                            if (v == 0 && !(nu_pf_tgt[PF_REPEAT] & ((1u << k) - 1u))) {   /* (once a step, its first stream: the ramp, wrapping at two octaves) */
                                rep_semis += pl_floorf((PP(PF_REPEAT, 2) - 0.5f) * 24.0f + 0.5f);
                                if (rep_semis > 24.0f || rep_semis < -24.0f) rep_semis = 0.0f;
                            }
                        }
                        continue;
                    }
                    if (NP.sync[k]) {                    /* on the beat: a grain at each of the division's steps */
                        float d = SYNC_BEATS[sync_idx(e->dens)];
                        int c = (int)pl_floorf(b1 / d) - (int)pl_floorf(b0 / d);
                        if (c > 2) c = 2;
                        while (c-- > 0) grain_spawn(e, k, v, h, len, norm);
                        continue;
                    }
                    q->wait[v] -= (float)n;
                    while (q->wait[v] <= 0.0f) {
                        float hz = dens_hz(e->dens), jit = 0.5f + pl_rng_unit(&rng);
                        grain_spawn(e, k, v, h, len, norm);
                        q->wait[v] += SR / hz * (e->spray > 0.0f ? jit : 1.0f);
                    }
                }
            }
        }
        /* the grains: a stream a bus effect works on alone, apart (its crush, its gate, its sends), then the rest */
        for (k = 0; k < NU_STREAMS; k++) {
            int j;
            if (!((bm_any >> k) & 1u)) { sg_g[k] = 1.0f; continue; }
            for (i = 0; i < n; i++) { ps_l[i] = 0.0f; ps_r[i] = 0.0f; }
            for (j = 0; j < NU_GRAINS; j++) if (G[j].on && G[j].s == k) grain_run(&G[j], ps_l, ps_r, n, len, e0, e1);
            for (i = 0; i < n; i++) {
                float dl = ps_l[i], dr = ps_r[i];
                if ((bm_c >> k) & 1u) {
                    uint32_t hold = 1u + (uint32_t)(39.0f * PP(PF_CRUSH, 1) * PP(PF_CRUSH, 1));
                    float q = pl_exp2f(15.0f - 14.0f * PP(PF_CRUSH, 0)), dv = 1.0f + 7.0f * PP(PF_CRUSH, 2), mx = PP(PF_CRUSH, 3);
                    if (++sc_c[k] >= hold) {
                        sc_c[k] = 0;
                        sc_l[k] = pl_floorf(pl_ftanh(dl * dv) * q + 0.5f) / q;
                        sc_r[k] = pl_floorf(pl_ftanh(dr * dv) * q + 0.5f) / q;
                    }
                    dl += (sc_l[k] - dl) * mx; dr += (sc_r[k] - dr) * mx;
                }
                if ((bm_g >> k) & 1u) {
                    float bt = b0 + (b1 - b0) * (float)i / (float)n, t = bt / REP_BEATS[rep_idx(PP(PF_GATE, 0))];
                    float open = t - pl_floorf(t) < 0.1f + 0.8f * PP(PF_GATE, 1) ? 1.0f : 1.0f - PP(PF_GATE, 2);
                    sg_g[k] += (open - sg_g[k]) * (0.5f - 0.495f * PP(PF_GATE, 3));
                    dl *= sg_g[k]; dr *= sg_g[k];
                } else sg_g[k] = 1.0f;
                l[i] += dl; r[i] += dr;
                if ((bm_t >> k) & 1u) thr_s[i] += (dl + dr) * 0.5f;
                if ((bm_h >> k) & 1u) hall_s[i] += (dl + dr) * 0.5f;
            }
        }
        for (k = 0; k < NU_GRAINS; k++)
            if (G[k].on && !((bm_any >> G[k].s) & 1u)) grain_run(&G[k], l, r, n, len, e0, e1);
    }

    /* the filter: one knob, low-pass to the left, high-pass to the right */
    {
        float c = pl_clampf(NP.filter + mod[LD_FILTER][NU_STREAMS], -1.0f, 1.0f), hz, g, kd, a1, a2, a3;
        int hp;
        filt_c += (c - filt_c) * 0.25f;
        c = filt_c;
        hp = c > 0.0f;
        hz = hp ? 20.0f * pl_exp2f(c * 9.5f) : 20.0f * pl_exp2f((1.0f + c) * 9.9f);
        if (hz > SR * 0.45f) hz = SR * 0.45f;
        rs = pl_clampf(NP.reso + mod[LD_RESO][NU_STREAMS] * 0.5f, 0.0f, 1.0f) * pl_minf(1.0f, pl_absf(c) * 8.0f);
        fc = hz;
        if (pl_absf(c) > 0.004f) {
            g = pl_tanf(PL_PI * fc / SR);
            kd = 2.0f - 1.93f * rs;
            a1 = 1.0f / (1.0f + g * (g + kd)); a2 = g * a1; a3 = g * a2;
            for (i = 0; i < n; i++) {
                float x0 = l[i], v3 = x0 - FL.ic2, v1 = a1 * FL.ic1 + a2 * v3, v2 = FL.ic2 + a2 * FL.ic1 + a3 * v3;
                FL.ic1 = 2.0f * v1 - FL.ic1; FL.ic2 = 2.0f * v2 - FL.ic2;
                l[i] = hp ? x0 - kd * v1 - v2 : v2;
                x0 = r[i]; v3 = x0 - FR.ic2; v1 = a1 * FR.ic1 + a2 * v3; v2 = FR.ic2 + a2 * FR.ic1 + a3 * v3;
                FR.ic1 = 2.0f * v1 - FR.ic1; FR.ic2 = 2.0f * v2 - FR.ic2;
                r[i] = hp ? x0 - kd * v1 - v2 : v2;
            }
        } else { FL.ic1 = FL.ic2 = FR.ic1 = FR.ic2 = 0.0f; }
    }

    /* the level, the delay (ping-pong, at half the rate), the room, the monitor */
    room = pl_clampf(NP.room + mod[LD_ROOM][NU_STREAMS] * 0.5f, 0.0f, 1.0f);
    fb = 0.70f + 0.27f * room; wet = room * 0.6f;
    verb_damp_sm = damp;
    {
        int clipped;
        dtime_s = delay_secs(NP.dtime, &clipped) * pl_exp2f(mod[LD_TIME][NU_STREAMS]);
        if (dtime_s > dl_max_s()) dtime_s = dl_max_s();
        dfb = pl_clampf(NP.dfb + mod[LD_FEEDBACK][NU_STREAMS] * 0.5f, 0.0f, 1.0f) * 1.02f;
        dmix = NP.dmix; dtone = 0.08f + 0.9f * NP.dtone * NP.dtone;
        if ((nu_pfx >> PF_THROW) & 1u) {                 /* THROW: into the delay, its own time, feedback, tone */
            int c2;
            dtime_s = delay_secs(PP(PF_THROW, 0), &c2);
            dmix = PP(PF_THROW, 3);
            dfb = PP(PF_THROW, 1) * 1.02f;
            dtone = 0.08f + 0.9f * PP(PF_THROW, 2) * PP(PF_THROW, 2);
        }
    }
    for (i = 0; i < n; i++) {
        float ol, or_, dl, dr, sl, sr;
        dl = l[i] * mg; dr = r[i] * mg;
        sl = bm_t ? thr_s[i] * mg : dl; sr = bm_t ? thr_s[i] * mg : dr;   /* (THROW on some streams: only theirs to the delay) */
        if (dmix > 0.001f || dly_yl != 0.0f) {
            float outl, outr;
            if (dly_odd) {                               /* a half-rate step: read, write */
                float target = dtime_s * SR * 0.5f, pos;
                dly_d += (target - dly_d) * 0.0015f;     /* (a new time glides there: tape) */
                pos = (float)dly_w - dly_d;
                if (pos < 0.0f) pos += (float)DL_N;
                dly_pl = dly_yl; dly_pr = dly_yr;
                dly_yl = dly_read(dly_l, pos); dly_yr = dly_read(dly_r, pos);
                dly_tl += (dly_yl - dly_tl) * dtone; dly_tr += (dly_yr - dly_tr) * dtone;
                dly_l[dly_w] = f16(pl_ftanh(((dly_inl + sl + dly_inr + sr) * 0.25f) * dmix + dly_tr * dfb));
                dly_r[dly_w] = f16(pl_ftanh(dly_tl * dfb));
                dly_w = (dly_w + 1u) & (DL_N - 1);
                outl = dly_tl; outr = dly_tr;
                if (pl_absf(dly_tl) + pl_absf(dly_tr) < 1e-5f && dmix <= 0.001f) dly_yl = dly_tl = dly_tr = 0.0f;
            } else {
                dly_inl = sl; dly_inr = sr;
                outl = dly_tl; outr = dly_tr;
            }
            dly_odd ^= 1;
            dl += outl; dr += outr;
        }
        if (nu_pfx & ~((bm_c ? 1u << PF_CRUSH : 0u) | (bm_g ? 1u << PF_GATE : 0u)) & (1u << PF_CRUSH | 1u << PF_GATE)) {
            uint32_t fx = nu_pfx & ~((bm_c ? 1u << PF_CRUSH : 0u) | (bm_g ? 1u << PF_GATE : 0u));
            float bt = b0 + (b1 - b0) * (float)i / (float)n;
            if (PFX(PF_CRUSH)) {                         /* driven, fewer samples, fewer steps, mixed */
                uint32_t hold = 1u + (uint32_t)(39.0f * PP(PF_CRUSH, 1) * PP(PF_CRUSH, 1));
                float q = pl_exp2f(15.0f - 14.0f * PP(PF_CRUSH, 0)), dv = 1.0f + 7.0f * PP(PF_CRUSH, 2), mx = PP(PF_CRUSH, 3);
                if (++crush_c >= hold) {
                    crush_c = 0;
                    crush_l = pl_floorf(pl_ftanh(dl * dv) * q + 0.5f) / q;
                    crush_r = pl_floorf(pl_ftanh(dr * dv) * q + 0.5f) / q;
                }
                dl += (crush_l - dl) * mx; dr += (crush_r - dr) * mx;
            }
            if (PFX(PF_GATE)) {                          /* on and off at its rate, its duty, its depth */
                float t = bt / REP_BEATS[rep_idx(PP(PF_GATE, 0))];
                float open = t - pl_floorf(t) < 0.1f + 0.8f * PP(PF_GATE, 1) ? 1.0f : 1.0f - PP(PF_GATE, 2);
                gate_g += (open - gate_g) * (0.5f - 0.495f * PP(PF_GATE, 3));
                dl *= gate_g; dr *= gate_g;
            }
        } else gate_g = 1.0f;
        if (i < mon_n) { dl += mon_l[i] * NP.monitor * 0.8f; dr += mon_r[i] * NP.monitor * 0.8f; }
        if ((nu_pfx >> PF_SPACE) & 1u) {                 /* SPACE: the room's lines at a quarter of the rate: a hall,
                                                     * four times as long, darker; its input low-cut */
            float x = bm_h ? hall_s[i] * mg : (dl + dr) * 0.5f, hc = 1.0f - pl_expf(-6.2832f * 40.0f * pl_powf(20.0f, PP(PF_SPACE, 3)) / SR), t;
            hall_hp += (x - hall_hp) * hc;
            hall_in += x - hall_hp;
            if (++hall_c >= 4u) {
                hall_c = 0;
                hall_pl = hall_l; hall_pr = hall_r;
                room_run(hall_in * 0.25f * 0.12f, &hall_l, &hall_r, 0.85f + 0.145f * PP(PF_SPACE, 0), 0.2f + 0.75f * PP(PF_SPACE, 1));
                hall_in = 0.0f;
            }
            t = (float)hall_c * 0.25f;
            dl += (hall_pl + (hall_l - hall_pl) * t) * PP(PF_SPACE, 2) * 1.4f;
            dr += (hall_pr + (hall_r - hall_pr) * t) * PP(PF_SPACE, 2) * 1.4f;
        } else if (room > 0.001f) {
            room_run((dl + dr) * 0.12f, &ol, &or_, fb, verb_damp_sm);
            dl += ol * wet; dr += or_ * wet;
        }
        l[i] = pl_ftanh(dl);
        r[i] = pl_ftanh(dr);
    }
    (void)dly_pl; (void)dly_pr;
    mon_n = 0;
    now_samples += (uint32_t)n;
}

int nu_voice_level(int v) { return (int)(venv[v] * 100.0f + 0.5f); }

/* ---------------------------------------------------------------- the capture */
static volatile uint8_t cap_state, cap_q;
static uint32_t cap_w;                   /* samples written */
static float cap_lp, cap_ph, in_peak;
static uint32_t cap_quiet;

void nu_capture_arm(int q)
{
    cap_state = CAP_IDLE;
    cap_q = (uint8_t)q;
    cap_w = 0;
    cap_lp = 0.0f; cap_ph = 0.0f;
    cap_quiet = 0;
    cap_state = CAP_ARMED;
}
static void cap_finish(void)
{
    cap_state = CAP_IDLE;
    if (cap_w < 256u) return;            /* nothing caught: the old sound stays (it was muted meanwhile) */
    SND.len = cap_w;
    nu_wave_dirty = 1;                   /* the main loop: the overview and the gain */
}
void nu_capture_stop(void)
{
    if (cap_state == CAP_REC) cap_finish();
    else cap_state = CAP_IDLE;
}
int nu_capture_state(void) { return cap_state; }
float nu_capture_secs(void) { return (float)(int32_t)cap_w / (cap_q == Q_HI ? 44100.0f : 32000.0f); }
float nu_capture_max_secs(int q) { return q == Q_HI ? (float)(NU_BYTES / 2u) / 44100.0f : (float)NU_BYTES / 32000.0f; }
float nu_in_level(void) { return in_peak; }

void nu_engine_input(const float *l, const float *r, int n)
{
    int i;
    float pk = 0.0f;
    for (i = 0; i < n; i++) {
        float a = pl_absf(l[i]), b = pl_absf(r[i]);
        if (a > pk) pk = a;
        if (b > pk) pk = b;
    }
    in_peak = pk > in_peak ? pk : in_peak * 0.97f;
    if (n <= 256) {                      /* heard as it comes (CAPTURE) */
        for (i = 0; i < n; i++) { mon_l[i] = l[i]; mon_r[i] = r[i]; }
        mon_n = n;
    }
    if (cap_state == CAP_ARMED && pk > 0.01f) {      /* a sound: go (the old one is muted while this one comes) */
        SND.len = 0;
        SND.q = cap_q;
        SND.rate = cap_q == Q_HI ? 44100u : 32000u;
        SND.gain = 1.0f;
        cap_state = CAP_REC;
    }
    if (cap_state != CAP_REC) return;
    for (i = 0; i < n; i++) {
        float m = (l[i] + r[i]) * 0.5f;
        if (cap_q == Q_HI) {
            if (cap_w >= NU_BYTES / 2u) { cap_finish(); return; }
            ((int16_t *)buf)[cap_w++] = (int16_t)(pl_clampf(m, -1.0f, 1.0f) * 32767.0f);
        } else {
            cap_lp += (m - cap_lp) * 0.62f;              /* (~11 kHz before 32 kHz) */
            cap_ph += 32000.0f / SR;
            if (cap_ph >= 1.0f) {
                cap_ph -= 1.0f;
                if (cap_w >= NU_BYTES) { cap_finish(); return; }
                buf[cap_w++] = ulaw_enc(cap_lp);
            }
        }
    }
}

uint8_t *nu_buf(void) { return buf; }

/* ---------------------------------------------------------------- for the screen */
uint32_t nu_engine_now(void) { return now_samples; }
float nu_engine_load(void) { return load_avg; }
void nu_engine_note_load(float f) { load_avg += (f - load_avg) * 0.05f; }
int nu_grains_active(void)
{
    int k, c = 0;
    for (k = 0; k < NU_GRAINS; k++) c += G[k].on;
    return c;
}
float nu_stream_head(int s)
{
    float h = SR_[s].head + SR_[s].drift_x;
    return pl_wrap01(h);
}
int nu_grain_dots(float *pos, uint8_t *stream, int cap)
{
    int k, c = 0;
    uint32_t len = SND.len;
    if (len < 2u) return 0;
    for (k = 0; k < NU_GRAINS && c < cap; k++)
        if (G[k].on && venv[G[k].v] > 0.02f) { pos[c] = G[k].p / (float)len; stream[c] = G[k].s; c++; }
    return c;
}

void nu_pc_counts(uint8_t c[12])
{
    int k;
    pl_memset(c, 0, 12);
    for (k = 0; k < NU_GRAINS; k++) if (G[k].on && G[k].pc < 12 && venv[G[k].v] > 0.02f && c[G[k].pc] < 255) c[G[k].pc]++;
}

/* the sound's note (main loop): YIN (de Cheveigné & Kawahara 2002) on three windows of its loudest part, 55 Hz ..
 * 1.5 kHz. Found: the three agree within half a semitone, each clear (its dip under 0.2). */
static float yin_at(uint32_t at, uint32_t W, uint32_t tmin, uint32_t tmax, float *clear)
{
    uint32_t t, i;
    float run = 0.0f, best = 2.0f, bt = 0.0f, d0 = 0.0f, d1 = 0.0f, c0 = 2.0f, c1 = 2.0f;
    int found = 0;
    for (t = 1; t <= tmax + 1u; t++) {
        float d = 0.0f, c;
        for (i = 0; i < W; i++) { float e = snd_at(at + i) - snd_at(at + i + t); d += e * e; }
        run += d;
        c = run > 0.0f ? d * (float)t / run : 1.0f;
        if (t > tmin + 1u && c1 < c0 && c1 <= c) {       /* a dip at t - 1 */
            if (!found && c1 < 0.2f) found = 1;
            if (c1 < best) {
                float den = c0 - 2.0f * c1 + c, sh = den > 0.0f ? 0.5f * (c0 - c) / den : 0.0f;
                best = c1; bt = (float)(t - 1u) + pl_clampf(sh, -0.5f, 0.5f);
            }
            if (found) break;                            /* the first clear dip: the period (not its multiples) */
        }
        d0 = d1; d1 = d; c0 = c1; c1 = c;
    }
    (void)d0;
    *clear = best;
    return bt;
}

int nu_detect(float *midi)
{
    uint32_t len = SND.len, rate = SND.rate, W = 1024u, tmin = rate / 1500u, tmax = rate / 55u, need = W + tmax + 2u, at, best_at = 0, k;
    float best_e = -1.0f, notes[3];
    int ok = 0, w;
    if (len < need + 3u * W) return 0;
    for (at = 0; at + need + 2u * W < len; at += W) {   /* the loudest stretch */
        float e = 0.0f;
        for (k = 0; k < W; k += 4u) { float v = snd_at(at + k); e += v * v; }
        if (e > best_e) { best_e = e; best_at = at; }
    }
    for (w = 0; w < 3; w++) {
        float clear, tau = yin_at(best_at + (uint32_t)w * W, W, tmin, tmax, &clear);
        if (clear < 0.25f && tau > 0.0f) { notes[ok++] = 69.0f + 12.0f * pl_log2f((float)rate / tau / 440.0f); }
    }
    if (ok < 2) return 0;
    if (ok == 3) {                                       /* the middle one */
        float a = notes[0], b = notes[1], c = notes[2], m = a > b ? (b > c ? b : (a > c ? c : a)) : (a > c ? a : (b > c ? c : b));
        notes[0] = m;
        if (pl_absf(a - m) > 0.5f && pl_absf(b - m) > 0.5f && pl_absf(c - m) > 0.5f) return 0;
    } else if (pl_absf(notes[0] - notes[1]) > 0.5f) return 0;
    *midi = notes[0];
    return 1;
}

/* main loop, after a capture: trim the quiet end, the level up to full, the overview */
void nu_wave_build(void)
{
    uint32_t len = SND.len, i, end;
    float pk = 0.0f;
    int c;
    if (len < 2u) return;
    for (i = 0; i < len; i++) { float a = pl_absf(snd_at(i)); if (a > pk) pk = a; }
    end = len;
    while (end > 256u && pl_absf(snd_at(end - 1u)) < pk * 0.02f) end--;   /* (the silence after the sound) */
    if (end < len) SND.len = len = end;
    SND.gain = pk > 0.0001f ? pl_clampf(0.9f / pk, 0.5f, 40.0f) : 1.0f;
    for (c = 0; c < NU_WAVE_W; c++) {
        uint32_t a = (uint32_t)((uint64_t)len * (uint32_t)c / NU_WAVE_W), b = (uint32_t)((uint64_t)len * (uint32_t)(c + 1) / NU_WAVE_W);
        float lo = 0.0f, hi = 0.0f;
        uint32_t st = (b - a) > 64u ? (b - a) / 64u : 1u;
        for (i = a; i < b; i += st) { float v = snd_at(i) * SND.gain; if (v < lo) lo = v; if (v > hi) hi = v; }
        nu_wave_lo[c] = (uint8_t)pl_clampi((int)(128.0f + lo * 127.0f), 0, 255);
        nu_wave_hi[c] = (uint8_t)pl_clampi((int)(128.0f + hi * 127.0f), 0, 255);
    }
    nu_wave_dirty = 0;
}

/* a sound to start with: bells and a breath, made up (until the first capture) */
void nu_demo_sound(void)
{
    static const int8_t NOTES[8] = {0, 7, 12, 3, 10, 15, 5, 19};
    uint32_t n = 32000u * 6u, i;
    float nz = 0.0f, lp = 0.0f;
    pl_rng_t rr = {12345u};
    if (n > NU_BYTES) n = NU_BYTES;
    SND.len = 0;
    SND.q = Q_LO;
    SND.rate = 32000;
    for (i = 0; i < n; i++) {
        float t = (float)(int32_t)i / 32000.0f, v = 0.0f;
        int k;
        for (k = 0; k < 8; k++) {                        /* a bell every 0.7 s */
            float t0 = 0.7f * (float)k, dt = t - t0;
            if (dt >= 0.0f && dt < 3.0f) {
                float f = 220.0f * pl_exp2f((float)NOTES[k] / 12.0f), e = pl_expf(-dt * 1.6f);
                float m = pl_fsin01(pl_wrap01(dt * f * 3.5f)) * 2.0f * e;
                v += pl_fsin01(pl_wrap01(dt * f + m * 0.3f)) * e * 0.22f;
            }
        }
        nz = pl_rng_unit(&rr) * 2.0f - 1.0f;            /* a breath swelling under it */
        lp += (nz - lp) * 0.08f;
        v += lp * 0.5f * pl_fsin01(pl_wrap01(t / 12.0f)) ;
        buf[i] = ulaw_enc(pl_clampf(v, -1.0f, 1.0f));
    }
    SND.len = n;
    nu_wave_dirty = 1;
}

/* The update over Bluetooth LE (firmware/playloop/fm1_upd.c) runs in a boot of its own, the sound never started: the
 * sound's buffer and the effects' lines are free RAM there. The i-th area -> its bytes in n, 0: no more */
uint8_t *nu_upd_mem(int i, uint32_t *n)
{
    switch (i) {
    case 0: *n = sizeof buf; return buf;
    case 1: *n = sizeof dly_l; return (uint8_t *)dly_l;
    case 2: *n = sizeof dly_r; return (uint8_t *)dly_r;
    case 3: *n = sizeof comb_l; return (uint8_t *)comb_l;
    case 4: *n = sizeof comb_r; return (uint8_t *)comb_r;
    default: return 0;
    }
}
