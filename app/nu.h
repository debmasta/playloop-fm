/* SPDX-License-Identifier: GPL-3.0-only
 * NUAGE FM-1: a granular cloud for the M-VAVE FM-1. Four streams read a sound caught from the USB cable (the
 * computer or the phone plays into the FM-1); grains, motion, a room. The app: nu_engine.c (the audio interrupt's
 * side) and nu_main.c (the main loop's: the controls, the screen). */
#ifndef NU_H
#define NU_H
#include <stdint.h>

#define NU_STREAMS 4
#define NU_GRAINS 32
#define NU_VOICES 4                      /* the keys: up to four clouds at once (POLY) */
#define NU_LFOS 2
#define NU_BYTES (288u * 1024u)          /* the sound, in the pool: LO 8 bit at 32 kHz ~9.2 s, HI 16 bit at 44.1 ~3.3 s (it fits Felucca's store) */
#define NU_WAVE_W 232                    /* the overview's columns */

enum { Q_LO, Q_HI };                     /* the capture's quality */
enum { CAP_IDLE, CAP_ARMED, CAP_REC };

typedef struct {
    float pos;                           /* 0..1 in the sound, where the stream reads (moves with scan) */
    float spray;                         /* 0..1: how far around pos a grain may start */
    float size;                          /* 0..1 -> 8 ms .. 1 s */
    float dens;                          /* 0..1 -> 0.5 .. 80 grains a second */
    int pitch;                           /* semitones -24..24 */
    float scan;                          /* -1..1: pos moves (a whole sound in ~4 s at the ends) */
    float pan;                           /* 0..1: how wide its grains spread */
    float level;                         /* 0..1 */
    float rev;                           /* 0..1: the chance a grain plays backwards */
    float drift;                         /* 0..1: pos wanders on its own */
    uint8_t on;
} nu_stream_t;

enum { K_TRANSPOSE, K_MONO, K_POLY };
enum { LD_OFF, LD_POS, LD_SIZE, LD_DENS, LD_PITCH, LD_SPRAY, LD_WIDTH, LD_LEVEL,       /* a stream's (or all four) */
       LD_FILTER, LD_RESO, LD_TIME, LD_FEEDBACK, LD_ROOM,                              /* the whole */
       LD_FX, LD_N };                       /* 0.7: a PERFORM effect's knob (target: effect x 4 + knob) */
enum { NLS_SINE, NLS_TRI, NLS_SAW, NLS_RAMP, NLS_SQUARE, NLS_SH, NLS_DRIFT, NLS_N };
typedef struct {
    float rate;                          /* 0..1: 0.02 .. 20 Hz, or along the divisions (sync) */
    float depth;                         /* -1..1 */
    uint8_t shape, dest, target, sync;   /* target: the stream 0..3, 4 all of them (LD_FX: effect x 4 + knob) */
} nu_lfo_t;

typedef struct {
    nu_stream_t st[NU_STREAMS];
    float shape;                         /* 0 soft (Hann) .. 1 sharp (a click and a tail) */
    float room;                          /* 0..1 the reverb */
    float master;                        /* 0..1 (the MASTER pot) */
    float monitor;                       /* 0..1: the cable's sound heard as it comes (CAPTURE) */
    int transpose;                       /* the keyboard, semitones */
    uint8_t gate;                        /* 1: the cloud sounds only while a key is held */
    uint8_t keys_down;
    uint8_t running;
    uint8_t freeze;                      /* the streams stop moving */
    /* (from here on: 0.2. A save from before keeps the defaults for these) */
    float filter;                        /* -1 low-pass closed .. 0 open .. +1 high-pass closed */
    float reso;                          /* 0..1 */
    float dtime, dfb, dmix, dtone;       /* the delay: its time (0..1 along the list), feedback, mix, tone (0 dark) */
    float bpm;                           /* the inner tempo (an outer clock, when it comes, wins) */
    float attack, release;               /* the keys' envelope, 0..1 */
    uint8_t keys;                        /* K_TRANSPOSE, K_MONO, K_POLY */
    uint8_t hold;                        /* the keys latch: a second press lets go */
    uint8_t sync[NU_STREAMS];            /* the stream's grains on the beat: DENS is then a division */
    nu_lfo_t lfo[NU_LFOS];
    /* (0.3: a save from before keeps the defaults for these) */
    float tune;                          /* semitones on every grain: the sound brought onto a C (found, or by hand) */
    float det_note;                      /* the sound's note as found (MIDI, with its cents), 0: none */
    float scatter;                       /* 0..1: each grain a note of the scale at random, up to two octaves around */
    uint8_t scale;                       /* NU_SCALES; 0: chromatic (no scale) */
    uint8_t key;                         /* the tonic, 0 C .. 11 B */
    uint8_t keymap;                      /* the keys play the scale's degrees */
    /* (0.5) */
    float pfp[12][4];                    /* the performance effects' four knobs each, 0..1 (nu_pf_param) */
} nu_params_t;

/* the keys' clouds, as the main loop holds them (not saved) */
typedef struct {
    volatile int8_t note[NU_VOICES];     /* semitones off the sound's own pitch */
    volatile uint8_t gate[NU_VOICES];
} nu_voices_t;
extern nu_voices_t NV;

extern nu_params_t NP;                   /* the main loop writes, the audio reads */

/* the sound */
typedef struct {
    volatile uint32_t len;               /* samples */
    uint32_t rate;                       /* 32000 or 44100 */
    uint8_t q;                           /* Q_LO, Q_HI */
    float gain;                          /* the capture's normalising gain */
} nu_sound_t;
extern nu_sound_t SND;
extern uint8_t nu_wave_lo[NU_WAVE_W], nu_wave_hi[NU_WAVE_W];   /* the overview, 0..255 around 128 */
extern volatile uint8_t nu_wave_dirty;

/* engine */
void nu_engine_init(float sr);
void nu_engine_render(float *l, float *r, int n);
void nu_engine_input(const float *l, const float *r, int n);   /* the cable's audio, this block (before the render) */
uint32_t nu_engine_now(void);
void nu_engine_note_load(float busy_fraction);
float nu_engine_load(void);
void nu_capture_arm(int q);             /* waits for a sound, then records */
void nu_capture_stop(void);
int nu_capture_state(void);
float nu_capture_secs(void);            /* recorded so far */
float nu_capture_max_secs(int q);
float nu_in_level(void);                /* the cable's peak, recent (0..1) */
int nu_grains_active(void);
float nu_stream_head(int s);            /* where stream s reads now, 0..1 (for the screen) */
int nu_grain_dots(float *pos, uint8_t *stream, int cap);   /* the live grains' places (the screen) */
/* 0.2: the clock, the LFOs, the delay, as the screen shows them */
void nu_clock_in(uint8_t status, uint32_t at);   /* main loop: MIDI clock / start / stop, when (samples) */
float nu_clock_bpm(void);
int nu_clock_ext(void);                 /* an outer clock is coming */
float nu_clock_beat(void);
float nu_lfo_value(int i);              /* -1..1, now */
const char *nu_sync_name(float dens);   /* DENS as a division */
const char *nu_lfo_rate_name(const nu_lfo_t *o, char *b, int cap);
const char *nu_delay_name(char *b, int cap);
int nu_voice_level(int v);
/* 0.3: scales, the sound's note */
#define NU_SCALES 17
const char *nu_scale_name(int i);
uint16_t nu_scale_mask(int i);          /* bit k: the note k semitones above the tonic */
int nu_scale_degree(int d);             /* main loop: the d-th degree of NP.scale on NP.key, semitones from C */
int nu_detect(float *midi);             /* main loop: the sound's note; 1 found (*midi), 0 none clear */
void nu_pc_counts(uint8_t c[12]);       /* the live grains, by note (C..B) */
void nu_app_note(uint8_t status, uint8_t note, uint8_t vel);
/* 0.4: the performance effects, FX held and a white key (nu_main.c): on while held, latched by a tap */
enum { PF_FREEZE, PF_REPEAT, PF_REVERSE, PF_TAPE, PF_OCTUP, PF_OCTDN, PF_SCATTER, PF_SWARM,
       PF_CRUSH, PF_GATE, PF_THROW, PF_SPACE, PF_N };
extern volatile uint32_t nu_pfx;        /* 1 << PF_..: on */
extern volatile uint8_t nu_pf_tgt[PF_N]; /* 0.7: the streams each effect works on (bit k: stream k; 0xF all), set as it comes on */
const char *nu_pf_param(int e, int k, char *val, int cap);   /* the effect's k-th knob: its name (0: none), its value */
void nu_pf_defaults(void);   /* main loop: a MIDI note in (USB, the jack) */              /* 0..100, its envelope now */
void nu_wave_build(void);               /* main loop: the overview from the sound */
void nu_demo_sound(void);
uint8_t *nu_upd_mem(int i, uint32_t *n);   /* the update's boot: free RAM areas (fm1_upd.c) */
uint8_t *nu_buf(void);                  /* the sound's bytes (the save) */
int plat_snd_save(const void *hdr, uint32_t hn, const uint8_t *data, uint32_t n);
int plat_snd_load(void *hdr, uint32_t hn, uint8_t *data, uint32_t n);               /* a first sound (no capture yet): a few seconds made up */
#endif
