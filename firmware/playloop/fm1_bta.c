/* SPDX-License-Identifier: GPL-3.0-only
 * PlayLoop FM BT: Bluetooth audio out (A2DP source, SBC) to headphones and speakers, on the FM-1's own radio (only in
 * the --bta build, PLAYLOOP_BTA=1; fm1_main.c includes it). The same port as GR!MM BT (debmasta/grimm btaudio.c):
 * the stack is Henri David's own Bluetooth stack from Optimist (firmware/bt/br: inquiry, page, Secure Simple Pairing,
 * L2CAP, AVDTP and AOSP's SBC encoder; firmware/bt/ble: the shared radio start-up and its stored-trim reader), as
 * fm1-base carries it (GPL-3.0-only OR MPL-2.0, taken here under GPL-3.0; the SBC encoder Apache-2.0, micro-ecc
 * BSD-2-Clause: firmware/bt/NOTICE.md). The radio's drivers are felucca-bsp's (firmware/playloop/bta).
 *
 * The audio interrupt only drops its block (16 bit) into a ring; the main loop encodes it (SBC) and queues the
 * packets. While the headphones play, the FM-1's own output is silent.
 * What is kept: our BR/EDR address and up to 4 remembered devices with their link keys, in one flash sector of its
 * own (0xE7000, outside PlayLoop's 24: sector BTA_SEC). */
#define FELUCCA_BT_AUDIO 1
#define FELUCCA_BT_AFH 1                        /* the channels a headset fails on leave the hopping (bt_afh.c) */
#define FELUCCA_BLE 0                           /* no BLE: the radio is BR/EDR's alone */
#define FELUCCA_BT_DIAG 0
#define FELUCCA_DUAL 0
#define FM1B_BTA_MEM 0
/* the memory: PlayLoop's RAM and pool are full, so the stack's buffers go where app_bta.ld leaves SRAM unused (as the
 * BLE build's app_ble.ld does): .bt_bss behind the RAM code (RAMTEXT), .bt_heap behind .noinit; both zeroed at boot.
 * The radio engine's own memory (its table, the LE window) stays in the pool */
/* (2.2: its voices' code fills RAMTEXT, and app_bta.ld gives the pool 12 KB of the main stack: the stack's state in the
 * pool, its audio queue behind the RAM code, its reception ring behind .noinit) */
#define IN_POOL __attribute__((section(".pool")))
#define BTI_DMA_ATTR __attribute__((section(".pool")))
#define BTA_ATTR __attribute__((section(".pool")))
#define BP_MQ_ATTR __attribute__((section(".bt_bss")))
#define BP_MQ 36u                                       /* (~315 ms of the stream queued) */
#define BTI_RING_ATTR __attribute__((section(".bt_heap")))
#define BT_HEAP __attribute__((section(".bt_heap")))
#define BTI_RING 12u
#define BA_ATTR IN_POOL
#define SY_TPS_Q8 (24000000u * 256u / 44100u)   /* TIMER4 ticks a sample, Q8 (bt_acl.c's latency figure) */
#define BTA_REV "BTA1"

/* no console: the stack's prints kept in a little ring of their last lines (NUAGE: shown on the Bluetooth page,
 * EDIT held; "btpage: " and the like left out); its option parser's two helpers */
#define CON_LINES 12u
#define CON_W 40u
static char con_ring[CON_LINES][CON_W], con_cur[CON_W];
static uint32_t con_n, con_w;
static void con_putc(char c)
{
    if (c == '\r')
        return;
    if (c == '\n') {
        uint32_t i;
        if (!con_n)
            return;
        for (i = 0; i < CON_W; i++)
            con_ring[con_w % CON_LINES][i] = i < con_n ? con_cur[i] : 0;
        con_ring[con_w % CON_LINES][CON_W - 1u] = 0;
        con_w++;
        con_n = 0;
        return;
    }
    if (c == ':' && con_n >= 3u && con_n <= 7u && con_cur[0] == 'b' && con_cur[1] == 't') {
        con_n = 0;                               /* ("btpage:", "bti:" and the like: the prefix dropped) */
        return;
    }
    if (c == ' ' && !con_n)
        return;
    if (con_n < CON_W - 1u)
        con_cur[con_n++] = c;
}
static void con_puts(const char *s) { while (*s) con_putc(*s++); }
static void con_hex(uint32_t v, uint32_t n)
{
    static const char H[] = "0123456789ABCDEF";
    while (n--)
        con_putc(H[(v >> (4u * n)) & 15u]);
}
static void con_dec(uint32_t v)
{
    char b[11];
    int i = 0;
    do { b[i++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (i--)
        con_putc(b[i]);
}
int plat_bta_log(int i, char *out, int cap)   /* the i-th line back (0 the newest) -> 1, 0 none */
{
    uint32_t k, w = con_w;
    if (i < 0 || (uint32_t)i >= CON_LINES || (uint32_t)i >= w || cap < 2)
        return 0;
    for (k = 0; k + 1u < (uint32_t)cap && con_ring[(w - 1u - (uint32_t)i) % CON_LINES][k]; k++)
        out[k] = con_ring[(w - 1u - (uint32_t)i) % CON_LINES][k];
    out[k] = 0;
    return 1;
}
static uint32_t con_num(const char **p, int *ok)
{
    const char *s = *p;
    uint32_t v = 0, n = 0;
    while (*s == ' ')
        s++;
    for (; *s >= '0' && *s <= '9'; s++, n++)
        v = v * 10u + (uint32_t)(*s - '0');
    *ok = n > 0;
    *p = s;
    return v;
}
static int con_word(const char **p, const char *w)
{
    const char *s = *p;
    while (*s == ' ')
        s++;
    while (*w && *s == *w)
        s++, w++;
    if (*w || (*s && *s != ' '))
        return 0;
    *p = s;
    return 1;
}

#define BLE_RAW_PIPE 1                          /* the update's BLE is upd_ble.c's (a unit of its own): no stand-ins here */
#define FM1_BLE_NO_ISR 1                        /* (its interrupt entries are upd_ble.c's too) */
#include "../bt/br/bt_audio.h"
struct ble_rf_trims;
static int gb_trims(struct ble_rf_trims *t);
#define BTI_RADIO_TRIMS gb_trims
#include "../bt/br/bt_inq.c"

/* the SDK board's values for the three constant records (fm1-base RF-CALIBRATION.md §3.1, §3.3, §3.4), as GR!MM BT */
static const struct ble_rf_trims GB_TRIMS = {{0x0B, 0x0B}, {1, 7, 4, 7, 11, 1, 7}, {0}, {0}};
static int gb_trims(struct ble_rf_trims *t)
{
    *t = GB_TRIMS;
    fm1_rf_cal_on = 1;
    return 1;
}

static void gb_attach(void) { bti_attach(); }  /* boot, IRQs off, before the RAM top is locked: the two vectors, held */

/* ---- the audio ring: the audio interrupt writes, the main loop reads */
#define GB_RN 2560u                             /* ~58 ms: the longest the main loop may stand still */
static int16_t gb_ring[2u * GB_RN] BT_HEAP;
static volatile uint32_t gb_rw, gb_rr, gb_drop;
static volatile uint8_t gb_streaming;           /* the headphones play: the FM-1's own output silent */
static volatile uint8_t gb_open;
static inline int16_t gb_s16(int32_t v)         /* a 24-bit word (full scale 2^22, Q15 << 7) as 16 bit, rounded */
{
    v = (v + 64) >> 7;
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}
static int gb_feed(const int32_t *o, uint32_t n)   /* the audio interrupt -> 1: streaming (mute the DAC) */
{
    uint32_t w = gb_rw, i, at;
    if (!gb_open)
        return 0;
    if (w - gb_rr + n > GB_RN) {                /* (full: this block left out) */
        gb_drop++;
        return gb_streaming;
    }
    at = w % GB_RN;
    for (i = 0; i < n; i++) {
        gb_ring[2u * at] = gb_s16(o[2u * i]);
        gb_ring[2u * at + 1u] = gb_s16(o[2u * i + 1u]);
        if (++at == GB_RN) at = 0;
    }
    RING_PUBLISH();
    gb_rw = w + n;
    return gb_streaming;
}
/* each stream begins with 300 ms of silence, then a 200 ms fade-in: the link's first packets carry nothing loud */
#define GB_HUSH 13230u
#define GB_RAMP 8820u
static uint32_t gb_hush = GB_HUSH, gb_ramp;
static void gb_pump(void)
{
    int32_t q[64];
    uint32_t i, r;
    gb_open = bta.mode != BTA_OFF;
    if (!gb_open) {
        gb_rr = gb_rw, gb_streaming = 0, gb_hush = GB_HUSH, gb_ramp = 0;
        return;
    }
    for (r = gb_rr; gb_rw - r >= 32u; r += 32u) {
        for (i = 0; i < 32u; i++) {
            uint32_t at = 2u * ((r + i) % GB_RN);
            q[2u * i] = gb_ring[at], q[2u * i + 1u] = gb_ring[at + 1u];
        }
        if (gb_hush) {
            for (i = 0; i < 64u; i++)
                q[i] = 0;
            gb_hush = gb_hush > 32u ? gb_hush - 32u : 0u;
        } else if (gb_ramp < GB_RAMP) {
            int32_t g = (int32_t)(gb_ramp * 256u / GB_RAMP);
            for (i = 0; i < 64u; i++)
                q[i] = q[i] * g >> 8;
            gb_ramp += 32u;
        }
        if (!bt_audio_feed(q, 32u)) {           /* (not streaming: what is waiting dropped; the next stream starts quiet) */
            r = gb_rw;
            gb_streaming = 0, gb_hush = GB_HUSH, gb_ramp = 0;
            break;
        }
        gb_streaming = 1;
    }
    gb_rr = r;
}

/* ---- what is kept: sector BTA_SEC, [magic][length][crc32] then the record */
#define GB_MAGIC 0x31414C50u                    /* "PLA1" */
struct gb_rec {
    uint8_t own[6], own_set, nmem;
    struct bta_mem mem[BTA_MEMS];
};
static struct gb_rec gb_rec IN_POOL;
static uint8_t gb_dirty;
static uint32_t gb_crc(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu, k;
    while (n--) {
        c ^= *p++;
        for (k = 0; k < 8u; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}
static void gb_from_rec(void)
{
    ble_cpy(bta.own, gb_rec.own, sizeof bta.own);
    bta.own_set = gb_rec.own_set;
    ble_cpy((uint8_t *)bta.mem, (const uint8_t *)gb_rec.mem, sizeof bta.mem);
    bta.nmem = gb_rec.nmem <= BTA_MEMS ? gb_rec.nmem : 0u;
}
static void gb_to_rec(void)
{
    ble_cpy(gb_rec.own, bta.own, sizeof bta.own);
    gb_rec.own_set = bta.own_set;
    ble_cpy((uint8_t *)gb_rec.mem, (const uint8_t *)bta.mem, sizeof gb_rec.mem);
    gb_rec.nmem = bta.nmem;
}
static uint8_t gb_buf[12 + sizeof(struct gb_rec)] IN_POOL __attribute__((aligned(4)));
static void gb_load(void)                       /* at power-on (a bad or no record: nothing kept) */
{
    uint32_t h[3];
    memset(&gb_rec, 0, sizeof gb_rec);
    if (plat_flash_read(BTA_SEC, 0, gb_buf, sizeof gb_buf))
        return;
    memcpy(h, gb_buf, sizeof h);
    if (h[0] != GB_MAGIC || h[1] != sizeof gb_rec || gb_crc(gb_buf + 12, h[1]) != h[2])
        return;
    memcpy(&gb_rec, gb_buf + 12, sizeof gb_rec);
    gb_from_rec();
}
static int gb_save(void)
{
    uint32_t h[3] = {GB_MAGIC, (uint32_t)sizeof gb_rec, gb_crc((const uint8_t *)&gb_rec, sizeof gb_rec)};
    int rc;
    memcpy(gb_buf, h, sizeof h);
    memcpy(gb_buf + 12, &gb_rec, sizeof gb_rec);
    if ((rc = plat_flash_erase(BTA_SEC)) != 0)
        return rc;
    if ((rc = plat_flash_prog(BTA_SEC, 12, gb_buf + 12, sizeof gb_rec)) != 0)
        return rc;
    return plat_flash_prog(BTA_SEC, 0, gb_buf, 12);   /* the header last: it commits */
}
static int gb_settled(void)                     /* nothing half-way on the radio: a flash window is safe now */
{
    uint32_t st = bta_state();
    return bta.mode == BTA_OFF || !(st == BTA_S_SCANNING || st == BTA_S_PAGING || st == BTA_S_LINKED || st == BTA_S_SETUP);
}

/* ---- the radio's start-up, once: some of its steps leave the flash (XIP) unusable for a moment, and the audio and
 * key interrupts run from the flash. So: the output silenced, both masked, the start-up, both back (as GR!MM BT) */
static void gb_radio_up(void)
{
    uint32_t f;
    if (bti_st.rf_up)
        return;
    f = irq_save();
    audio_silence();
    irq_restore(f);
    fm1_irq_mask(FM1_IRQ_ALNK0);
    fm1_irq_mask(FM1_IRQ_TIMER5);
    (void)bti_radio_up();
    fm1_irq_unmask(FM1_IRQ_TIMER5);
    fm1_irq_unmask(FM1_IRQ_ALNK0);
}

/* ---- the main loop: the receptions; after a fresh pairing the link is let go and the device paged again with the
 * new key, up to GB_TRIES pages GB_GAP_MS apart */
#define GB_TRIES 5u
#define GB_GAP_MS 4000u
static uint8_t gb_tries, gb_loop_ok, gb_pumping;
static uint32_t gb_t, gb_msg_t;
static const char *gb_msg;                      /* a word for the screen, a few seconds */
static void gb_say(const char *m) { gb_msg = m; gb_msg_t = fm1_ms; }
static void gb_idle(void)                       /* the screen's waits (lcd_drain): the ring emptied there too */
{
    if (!gb_loop_ok || gb_pumping)
        return;
    gb_pumping = 1;
    gb_pump();
    gb_pumping = 0;
}
/* ---- the update link's serial channel (NUAGE): lines from the phone's page, answered.
 *   HELLO          -> NUAGE FM-1 <version> OK
 *   PING x         -> PONG x
 *   BULK n         then n bytes -> GOT n <ms> <sum of the bytes> (the link's speed, its bytes checked) */
static char ser_line[64];
static uint32_t ser_n, ser_left, ser_total, ser_t0, ser_sum;
static uint8_t ser_out[256];
static uint32_t ser_on;

static void ser_put(const char *s) { while (*s && ser_on < sizeof ser_out) ser_out[ser_on++] = (uint8_t)*s++; }
static void ser_num(uint32_t v)
{
    char b[12];
    int i = 11;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v && i);
    ser_put(b + i);
}
static uint32_t ser_atou(const char *s) { uint32_t v = 0; while (*s >= '0' && *s <= '9') v = v * 10u + (uint32_t)(*s++ - '0'); return v; }
static int ser_is(const char *l, const char *w) { while (*w) if (*l++ != *w++) return 0; return *l == 0 || *l == ' '; }

static void ser_cmd(const char *l)
{
    if (ser_is(l, "HELLO")) {
#ifdef PL_VERSION
        ser_put("NUAGE FM-1 " PL_VERSION " OK\n");
#else
        ser_put("NUAGE FM-1 OK\n");
#endif
        gb_say("phone: hello");
    } else if (ser_is(l, "PING")) {
        ser_put("PONG");
        ser_put(l + 4);
        ser_put("\n");
    } else if (ser_is(l, "BULK")) {
        ser_left = ser_total = ser_atou(l + 5);
        ser_t0 = fm1_ms;
        ser_sum = 0;
        gb_say("phone: receiving");
    } else {
        ser_put("? ");
        ser_put(l);
        ser_put("\n");
    }
}

static void bt_ser_open(int open)
{
    ser_n = ser_left = 0;
    ser_on = 0;
    gb_say(open ? "phone: open" : "phone: closed");
}

static void bt_ser_rx(const uint8_t *p, uint32_t n)
{
    while (n) {
        if (ser_left) {
            uint32_t k = n < ser_left ? n : ser_left, i;
            for (i = 0; i < k; i++)
                ser_sum += p[i];
            p += k, n -= k, ser_left -= k;
            if (!ser_left) {
                ser_put("GOT ");
                ser_num(ser_total);
                ser_put(" ");
                ser_num(fm1_ms - ser_t0);
                ser_put(" ");
                ser_num(ser_sum);
                ser_put("\n");
                gb_say("phone: received");
            }
            continue;
        }
        if (*p == '\n' || *p == '\r') {
            ser_line[ser_n] = 0;
            if (ser_n)
                ser_cmd(ser_line);
            ser_n = 0;
        } else if (ser_n < sizeof ser_line - 1u)
            ser_line[ser_n++] = (char)*p;
        p++, n--;
    }
}

static void ser_flush(void)
{
    uint32_t k;
    if (!ser_on || bp.txw - bp.txr > BP_TXQ / 2u)
        return;
    k = brf_send(ser_out, ser_on > 120u ? 120u : ser_on);
    if (k) {
        uint32_t i;
        for (i = k; i < ser_on; i++)
            ser_out[i - k] = ser_out[i];
        ser_on -= k;
    }
}

static void gb_poll(void)
{
    gb_loop_ok = 1;
    bti_poll();
    ser_flush();
    gb_pumping = 1;
    gb_pump();
    gb_pumping = 0;
    if (bta.key_new) {                          /* (our address made, a device bonded or forgotten: kept when quiet) */
        bta.key_new = 0;
        gb_to_rec();
        gb_dirty = 1;
    }
    if (gb_dirty && gb_settled() && !ui_playing()) {
        gb_dirty = 0;
        if (gb_save())
            gb_say("not saved");
    }
    if (bta.mode == BTA_OFF)
        return;
    if (bta_rejoin()) {
        gb_tries = 1;
        gb_t = fm1_ms;
        gb_say("paired: connecting");
        return;
    }
    {
        const char *w = bta_lost();
        if (w)
            gb_say(w);
    }
    if (gb_tries && bta_state() == BTA_S_STREAMING)
        gb_tries = 0;
    else if (gb_tries && bta_state() == BTA_S_FAILED && fm1_ms - gb_t >= GB_GAP_MS) {
        if (gb_tries >= GB_TRIES || !bta.nmem || bta_is_tel(bta.mem[0].name)) {
            gb_tries = 0;
            gb_say("no answer");
        } else {
            gb_tries++;
            gb_t = fm1_ms;
            (void)bta_page(bta.mem[0].addr);
        }
    }
}

/* ---- the app's calls (pl_ui.h plat_bta_*) */
static int gb_found_of_row(uint32_t r)          /* -> the found device's index, -1: a remembered one or none */
{
    uint32_t i, k = bta.nmem;
    if (r < bta.nmem)
        return -1;
    for (i = 0; i < bta.n; i++)
        if (!bta_mem_of(bta.d[i].addr) && k++ == r)
            return (int)i;
    return -1;
}
int plat_bta_avail(void) { return 1; }
int plat_bta_on(void) { return bta.mode != BTA_OFF; }
void plat_bta_power(int on)
{
    if (on) {
        gb_radio_up();
        if (bta.mode == BTA_OFF) {
            bta_start(BTA_MAN);
            bta_front_audio();
            if (bta.nmem && !bta_is_tel(bta.mem[0].name) && bta_page(bta.mem[0].addr))   /* (the last device used: connected again, a few tries) */
                gb_tries = 1, gb_t = fm1_ms;
        }
    } else if (bta.mode != BTA_OFF) {
        bta_stop();
        gb_tries = 0;
    }
}
void plat_bta_scan(void)
{
    gb_radio_up();
    if (bta.mode == BTA_OFF)
        bta_start(BTA_MAN);
    bta_scan(1);
}
int plat_bta_rows(void)                         /* the remembered devices first (0: the last one used), then the found */
{
    uint32_t n = bta.nmem, i;
    for (i = 0; i < bta.n; i++)
        if (!bta_mem_of(bta.d[i].addr))
            n++;
    return (int)n;
}
int plat_bta_row(int r, char *name)             /* row r's name (17 bytes) -> 1 remembered, 2 found, 0 none */
{
    int f;
    if (r < 0) {
        name[0] = 0;
        return 0;
    }
    if ((uint32_t)r < bta.nmem) {
        str_cpy(name, bta.mem[r].name, 17u);
        return 1;
    }
    if ((f = gb_found_of_row((uint32_t)r)) >= 0) {
        str_cpy(name, bta_dev_name((uint32_t)f), 17u);   /* (a phone's: "TEL" and its name, bta_named) */
        return 2;
    }
    name[0] = 0;
    return 0;
}
int plat_bta_connect(int r)                     /* -> 0 paging, -1 nothing there */
{
    int f;
    bta_upd = 0;
    if (r < 0)
        return -1;
    gb_radio_up();
    if (bta.mode == BTA_OFF)
        bta_start(BTA_MAN);
    gb_tries = 0;
    if ((uint32_t)r < bta.nmem) {
        uint32_t st = bta_state();
        if ((st == BTA_S_LINKED || st == BTA_S_SETUP || st == BTA_S_STREAMING || st == BTA_S_PAGING) &&
            ble_eq(bp.remote, bta.mem[r].addr, 6))
            return 0;                           /* (that device already: paging it again would end its link) */
        if (r)
            bta_front((uint32_t)r);
        if (!bta_page(bta.mem[0].addr))
            return -1;
        gb_tries = 1, gb_t = fm1_ms;
        return 0;
    }
    if ((f = gb_found_of_row((uint32_t)r)) < 0)
        return -1;
    bta_pick((uint32_t)f);
    return 0;
}
/* NUAGE: the update link, to a phone: paired, encrypted, idle; the phone's page opens a serial channel (RFCOMM) */
int plat_bta_connect_upd(int r)
{
    int k = plat_bta_connect(r);
    bta_upd = 1;
    return k;
}
void plat_bta_hangup(void) { bta_hangup(); gb_tries = 0; }
int plat_bta_forget(int r)
{
    if (r < 0 || (uint32_t)r >= bta.nmem)
        return -1;
    bta_forget((uint32_t)r);
    bta.key_new = 1;
    return 0;
}
int plat_bta_state(void) { return (int)bta_state(); }
const char *plat_bta_status(void)               /* a fresh word (a few seconds), else the state */
{
    static const char *const N[13] = {"off", "scanning", "found", "none found", "connecting", "linked", "setting up",
                                      "playing", "refused", "no device", "failed", "ready", "update link"};
    uint32_t st = bta_state();
    if (gb_msg && fm1_ms - gb_msg_t < 3000u)
        return gb_msg;
    if (st == BTA_S_UPDATE && brf.open)
        return "phone here";
    return st < 13u ? N[st] : "?";
}
const char *plat_bta_rev(void) { return BTA_REV; }

#include "nu.h"                                 /* (the sound's pool: free in the update's boot) */
#define UPD_NAME "NUAGE"
#define UPD_GFX_RESET() (g_color_on = 0, g_plane(0), g_noclip())
static uint8_t *upd_mem(int i, uint32_t *n)    /* the sound's areas, then Bluetooth audio's ring (not started) */
{
    if (i == 5) { *n = sizeof gb_ring; return (uint8_t *)gb_ring; }
    return i < 5 ? nu_upd_mem(i, n) : 0;
}
#include "fm1_upd.c"                            /* NUAGE: the update from a phone over Bluetooth LE */
