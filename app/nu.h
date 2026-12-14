/* SPDX-License-Identifier: GPL-3.0-only
 * NUAGE FM-1: a granular cloud for the M-VAVE FM-1. Four streams read a sound caught from the USB cable (the
 * computer or the phone plays into the FM-1); grains, motion, a room. The app: nu_engine.c (the audio interrupt's
 * side) and nu_main.c (the main loop's: the controls, the screen). */
#ifndef NU_H
#define NU_H
#include <stdint.h>

#define NU_STREAMS 4
#define NU_GRAINS 28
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
} nu_params_t;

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
typedef struct { float pos, env, semis, pan, amp; uint8_t back, stream; } nu_grain_view_t;
int nu_grain_info(nu_grain_view_t *v, int cap);
float nu_out_level(void);               /* the output's peak, recent (VISION) */
/* VISION (nu_vision.c): the cloud as light */
void nu_vision_frame(int show_overlay);
void nu_vision_knob(int k, int d);
void nu_vision_mode(int d);
void nu_vision_color(int d);
void nu_vision_kick(void);
const char *nu_vision_names(int k, char *val, int cap);   /* the knob's name, its value as text */
const char *nu_vision_mode_name(void);
const char *nu_vision_color_name(void);
void nu_wave_build(void);               /* main loop: the overview from the sound */
void nu_demo_sound(void);
uint8_t *nu_buf(void);                  /* the sound's bytes (the save) */
int plat_snd_save(const void *hdr, uint32_t hn, const uint8_t *data, uint32_t n);
int plat_snd_load(void *hdr, uint32_t hn, uint8_t *data, uint32_t n);               /* a first sound (no capture yet): a few seconds made up */
#endif
