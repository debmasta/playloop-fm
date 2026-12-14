/* SPDX-License-Identifier: GPL-3.0-only
 * NUAGE FM-1: the sound. Runs in the audio interrupt (nu_engine_render, nu_engine_input); the main loop only writes
 * NP and reads back what the screen shows. */
#include "nu.h"
#include "pl_math.h"
#include "pl_port.h"

nu_params_t NP;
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
    uint8_t on, s;
} grain_t;
static grain_t G[NU_GRAINS];

typedef struct {
    float head;                          /* 0..1, where it reads now (pos + scan + drift) */
    float wait;                          /* samples to the next grain */
    float drift_v, drift_t, drift_x;     /* the wander: where it heads, its smoothed value */
    float last_pos;
} stream_rt_t;
static stream_rt_t SR_[NU_STREAMS];
static float gate_amp, out_peak;
float nu_out_level(void) { return out_peak; }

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
    SND.rate = 32000;
    SND.q = Q_LO;
    SND.gain = 1.0f;
}

static float size_s(float u) { return 0.008f * pl_powf(125.0f, u); }   /* 8 ms .. 1 s */
static float dens_hz(float u) { return 0.5f * pl_powf(160.0f, u); }    /* 0.5 .. 80 a second */

static void grain_spawn(int s, uint32_t len)
{
    const nu_stream_t *p = &NP.st[s];
    stream_rt_t *r = &SR_[s];
    grain_t *g = 0;
    int i;
    float semis, rate, start, pn, dur;
    for (i = 0; i < NU_GRAINS; i++) if (!G[i].on) { g = &G[i]; break; }
    if (!g) return;                                  /* all busy: skip this one */
    dur = size_s(p->size) * SR;
    if (dur < 32.0f) dur = 32.0f;
    semis = (float)(p->pitch + NP.transpose) + (pl_rng_unit(&rng) - 0.5f) * p->spray * 0.6f;   /* (a little detune with the spray) */
    rate = (float)SND.rate / SR * pl_exp2f(semis / 12.0f);
    start = r->head + (pl_rng_unit(&rng) - 0.5f) * p->spray;
    start = pl_wrap01(start) * (float)len;
    g->inc = pl_rng_unit(&rng) < p->rev ? -rate : rate;
    g->p = start;
    g->ph = 0.0f;
    g->phinc = 1.0f / dur;
    pn = 0.5f + (pl_rng_unit(&rng) - 0.5f) * p->pan;    /* 0 left .. 1 right */
    {
        float over = dens_hz(p->dens) * size_s(p->size), a = p->level / (over > 1.0f ? pl_powf(over, 0.5f) : 1.0f);
        g->gl = a * pl_fsin01((1.0f - pn) * 0.25f);
        g->gr = a * pl_fsin01(pn * 0.25f);
    }
    g->s = (uint8_t)s;
    g->on = 1;
}

void nu_engine_input(const float *l, const float *r, int n);

static float mon_l[256], mon_r[256];
static int mon_n;

void nu_engine_render(float *l, float *r, int n)
{
    int i, k;
    uint32_t len = SND.len;
    float room = NP.room, fb = 0.70f + 0.27f * room, damp = 0.25f, wet = room * 0.6f;
    float gate_t = (NP.gate ? (NP.keys_down ? 1.0f : 0.0f) : 1.0f) * (NP.running ? 1.0f : 0.0f);
    float att = 1.0f - pl_expf(-1.0f / (0.010f * SR)), rel = 1.0f - pl_expf(-1.0f / (0.40f * SR));
    float mg = NP.master * NP.master * 1.8f * SND.gain;
    if (NP.shape != win_shape) win_build(NP.shape);
    verb_damp_sm = damp;
    for (i = 0; i < n; i++) { l[i] = 0.0f; r[i] = 0.0f; }

    if (len > 64u && SND.gain > 0.0f) {
        /* the streams: their heads move, grains start */
        for (k = 0; k < NU_STREAMS; k++) {
            const nu_stream_t *p = &NP.st[k];
            stream_rt_t *q = &SR_[k];
            float sc = NP.freeze ? 0.0f : p->scan * p->scan * p->scan * 0.25f;   /* sounds a second */
            if (!NP.freeze && p->drift > 0.0f) {         /* the wander: a new aim now and then, followed slowly */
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
                float h = pl_wrap01(q->head + q->drift_x);
                if (!p->on || p->level <= 0.0f || (gate_t <= 0.0f && gate_amp < 0.001f)) continue;
                q->wait -= (float)n;
                while (q->wait <= 0.0f) {
                    float hz = dens_hz(p->dens), jit = 0.5f + pl_rng_unit(&rng);
                    float save = q->head;
                    q->head = h;
                    grain_spawn(k, len);
                    q->head = save;
                    q->wait += SR / hz * (p->spray > 0.0f ? jit : 1.0f);
                }
            }
        }
        /* the grains */
        for (k = 0; k < NU_GRAINS; k++) {
            grain_t *g = &G[k];
            float p, ph, inc, phinc, gl, gr, flen;
            if (!g->on) continue;
            p = g->p; ph = g->ph; inc = g->inc; phinc = g->phinc; gl = g->gl; gr = g->gr; flen = (float)len;
            for (i = 0; i < n; i++) {
                float x = ph * 256.0f, w, v;
                int xi = (int)x;
                w = win_tab[xi] + (win_tab[xi + 1] - win_tab[xi]) * (x - (float)xi);
                v = snd_read(p, len) * w;
                l[i] += v * gl;
                r[i] += v * gr;
                p += inc;
                if (p >= flen) p -= flen;
                else if (p < 0.0f) p += flen;
                ph += phinc;
                if (ph >= 1.0f) { g->on = 0; break; }
            }
            g->p = p; g->ph = ph;
        }
    }
    /* the gate, the room, the monitor, the level */
    for (i = 0; i < n; i++) {
        float a, ol, or_, dl, dr;
        gate_amp += (gate_t - gate_amp) * (gate_t > gate_amp ? att : rel);
        a = gate_amp * mg;
        dl = l[i] * a; dr = r[i] * a;
        if (i < mon_n) { dl += mon_l[i] * NP.monitor * 0.8f; dr += mon_r[i] * NP.monitor * 0.8f; }
        if (room > 0.001f) {
            room_run((dl + dr) * 0.12f, &ol, &or_, fb, verb_damp_sm);
            dl += ol * wet; dr += or_ * wet;
        }
        l[i] = pl_ftanh(dl);
        r[i] = pl_ftanh(dr);
    }
    {   /* the output's peak, for VISION */
        float pk = 0.0f;
        for (i = 0; i < n; i += 4) { float a = pl_absf(l[i]) + pl_absf(r[i]); if (a > pk) pk = a; }
        out_peak = pk * 0.5f > out_peak ? pk * 0.5f : out_peak * 0.95f;
    }
    mon_n = 0;
    now_samples += (uint32_t)n;
}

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
        if (G[k].on) { pos[c] = G[k].p / (float)len; stream[c] = G[k].s; c++; }
    return c;
}

/* the live grains for VISION: place 0..1, envelope 0..1, semitones off the sound's own pitch, pan -1..1, level */
int nu_grain_info(nu_grain_view_t *v, int cap)
{
    int k, c = 0;
    uint32_t len = SND.len;
    if (len < 2u) return 0;
    for (k = 0; k < NU_GRAINS && c < cap; k++) {
        const grain_t *g = &G[k];
        float a, ph;
        if (!g->on) continue;
        ph = g->ph;
        v[c].pos = g->p / (float)len;
        v[c].env = pl_fsin01(ph * 0.5f);
        v[c].semis = 12.0f * pl_log2f(pl_absf(g->inc) * SR / (float)SND.rate);
        a = g->gl + g->gr;
        v[c].pan = a > 0.0001f ? (g->gr - g->gl) / a : 0.0f;
        v[c].amp = a;
        v[c].back = g->inc < 0.0f;
        v[c].stream = g->s;
        c++;
    }
    return c;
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
