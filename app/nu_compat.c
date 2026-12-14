/* SPDX-License-Identifier: GPL-3.0-only
 * NUAGE FM-1: what the platform layer (inherited from PlayLoop FM BT) still asks of the app, answered for a granular
 * box: no sequencer, no songs, no kits. MIDI clock and notes in go to NUAGE; the screen mirror, the Launchpad: quiet. */
#include "nu.h"
#include "pl_app.h"
#include "pl_ui.h"
#include "pl_platform.h"

seq_t Q;
chan_t CH[NTRK];

void eng_note_load(float busy_fraction) { nu_engine_note_load(busy_fraction); }
uint32_t eng_now(void) { return nu_engine_now(); }
void eng_set_stems(int on) { (void)on; }
const float *eng_stem(int c) { static float z[256]; (void)c; return z; }
int eng_sync_out(void) { return 0; }
void grid_event(uint8_t status, uint8_t d1, uint8_t d2) { (void)status; (void)d1; (void)d2; }
void grid_mono_key(int x, int y, int down) { (void)x; (void)y; (void)down; }
void seq_clock_in(uint8_t st, uint32_t at) { nu_clock_in(st, at); }
void seq_schedule(uint32_t extra) { (void)extra; }
int store_blob_max(void) { return 0; }
int store_slot_raw(int slot) { (void)slot; return 0; }
int store_snap(void) { return -1; }
const uint8_t *store_snap_bytes(void) { static uint8_t z[4]; return z; }
uint8_t *store_upload(void) { static uint8_t z[4]; return z; }
void store_upload_end(void) {}
int store_user_raw(void) { return 0; }
int ui_kit_in(int i, const uint8_t *raw, int n) { (void)i; (void)raw; (void)n; return 0; }
void ui_kit_in_done(void) {}
int ui_kit_out(int i, uint8_t *raw, int cap) { (void)i; (void)raw; (void)cap; return 0; }
void ui_notes_in(uint8_t status, uint8_t note, uint8_t vel) { nu_app_note(status, note, vel); }
int ui_playing(void) { return 0; }
void ui_touch_bend(int px) { (void)px; }
uint32_t ui_touch_keys(int x, int y) { (void)x; (void)y; return 0; }
int ui_xfer_ask(int kind, int len) { (void)kind; (void)len; return 0; }
void ui_xfer_done(void) {}
int ui_xfer_slot(int slot, int len) { (void)slot; (void)len; return 0; }
int ui_xfer_state(void) { return 0; }
int ui_xfer_user(int len) { (void)len; return 0; }
