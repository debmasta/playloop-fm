/* SPDX-License-Identifier: GPL-3.0-only */
/* The update from a phone over Bluetooth LE, the part that keeps running while the flash is written over.
 *
 * A unit of its own: the linker puts its code and constants first in the flash, right after the entry (app_bta.ld,
 * _upd_lo .. _upd_hi), so the app area's sectors [0, protect) hold it and nothing else this boot runs; from the PLAY
 * that starts the install, nothing outside this unit and the RAM code runs (tools/build.py checks its calls). The
 * radio runs Optimist's own BLE stack (firmware/bt/ble, route C, verified on an FM-1 there) as a peripheral
 * "NUAGE XXXX"; its BLE-MIDI characteristic is a plain byte pipe (BLE_RAW_PIPE): a web page (Web Bluetooth) writes
 * frames, the FM-1 answers in notifications.
 *
 * The page holds the new package's flash.bin; the app area [0x4000, 0x93000) is 143 sectors of 4 KiB, raw (SFC-
 * encrypted, as flash.bin has them). It asks for the CRC-32 of the sectors here and sends those that differ, each
 * checked: a sector at or past `protect` is written at once (erased, programmed, read back), one below waits in RAM
 * and is written last, from RAM code, before the reset. Any size of firmware goes in. A link lost halfway: the FM-1
 * stays here and advertises; the page connects again, compares again and sends what is still different.
 *
 * Frames, page -> FM-1 (one write each):
 *   'H'                          hello               -> 'h' 2 slots mtu_lo mtu_hi protect streaming
 *   'T' first count              CRC-32 of sectors   -> 't' first count crc32 x count (LE)
 *   'G' n k                      n sectors to come, k of them below protect
 *                                                    -> (PLAY on the FM-1, or at once when streaming) 'g' 1 / 'q'
 *   'B' sec                      a sector begins
 *   'D' sec off_lo off_hi data   bytes of it
 *   'E' sec crc32                its end             -> 'e' sec 1 (written / kept), 0 (bad: again), 2 (flash fault)
 *   'C'                          all sent            -> 'c' 1, then the kept sectors written and a reset ('c' 0: some
 *                                                       kept sector is missing)
 * FM-1 -> page, by itself: 'q' (cancelled on the FM-1).
 *
 * The memory kept and put back (the page MEMOIRE; 'h' says so: its eighth byte 1). Sector numbers from 0x93 on are the
 * flash's own (offset / 4096): what the firmwares keep there, [0x93000, 0xE0000) and [0xE5000, 0xFF000), whichever
 * wrote it. 'T' takes them; 'G' .. 'C' write them as they do the app's (each at once, checked); and
 *   'R' sec                      a sector asked      -> 'r' sec off_lo off_hi data, until its 4096 bytes are out */
#define BLE_RAW_PIPE 1
#define BLE_LL_TX_RING 512u
#if PLAYLOOP_LINK                              /* (the Wi-Fi's radio has the same driver: this unit's entries, their own names) */
#define isr_ble_event upd_isr_ble_event
#define isr_ble_rx upd_isr_ble_rx
#define ble_wl82_event_irq upd_ble_wl82_event_irq
#define ble_wl82_rx_irq upd_ble_wl82_rx_irq
#endif
#include "upd_cfg.h"                           /* the firmware's: BLE_DEVICE_NAME */
#define BLE_NAME_SEP " "
#define BLE_API static
#define RING_PUBLISH() __asm__ volatile("" ::: "memory")
#include <stdint.h>
#include "fm1_cc.h"
#define fm1_crash upd_unused_crash             /* (fm1_irq.h's fault record and handler are the firmware's: unused here, */
#define fm1_crash_ctx upd_unused_crash_ctx     /*  and dropped by the linker) */
#define fm1_fault_c upd_unused_fault_c
#define fm1_fatal_stubs upd_unused_stubs       /* (its entries' table: the firmware's, named here only by the unused) */
#include "fm1_irq.h"
#undef fm1_crash
#undef fm1_crash_ctx
#undef fm1_fault_c
#undef fm1_fatal_stubs
const char upd_unused_stubs[8];static void fm1_fault(const fm1_crash_t *c) { (void)c; for (;;) ; }   /* (that unused handler's report: never taken) */
#include "fm1_time.h"
#include "fm1_sys.h"
#include "fm1_lcd_hw.h"
#include "fm1_ble.h"
#include "../bt/ble/ble_stack.c"
#include "upd_ble.h"

#define UPD_RING 8192u                         /* the received frames, at the start of the first RAM area */
#define UPD_SCRATCH 2048u                      /* then work buffers: a read-back, a frame, the kept sectors' list */
#define UPD_SLOTS_MAX 120u

extern char _upd_hi[];

/* the C library's three this unit's code calls (struct copies): its own, so it reaches only itself (the names bound
 * to these inside this object) */
void *upd_memcpy(void *d, const void *s, uint32_t n);
void *upd_memset(void *d, int c, uint32_t n);
void *upd_memmove(void *d, const void *s, uint32_t n);
void *upd_memcpy(void *d, const void *s, uint32_t n)
{
    uint8_t *a = d;
    const uint8_t *b = s;
    while (n--) *a++ = *b++;
    return d;
}
void *upd_memset(void *d, int c, uint32_t n)
{
    uint8_t *a = d;
    while (n--) *a++ = (uint8_t)c;
    return d;
}
void *upd_memmove(void *d, const void *s, uint32_t n)
{
    uint8_t *a = d;
    const uint8_t *b = s;
    if (a < b) while (n--) *a++ = *b++;
    else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}                         /* (app_bta.ld) the end of this unit's code and constants */

static struct upd_hw hw;                       /* (a copy in RAM) */
static struct upd_info info;
static uint8_t *rx;                            /* UPD_RING bytes: [len lo, len hi, bytes..] */
static volatile uint32_t rx_w, rx_r;
#define TXN 4u
static uint8_t tx[TXN][64] __attribute__((section(".bt_bss"))), tx_len[TXN];   /* (behind the RAM code: RAM is full) */
static volatile uint32_t tx_w, tx_r;
static uint8_t slot_of[UPD_SECS];              /* a kept sector -> its slot + 1 */
static uint8_t sec_of[UPD_SLOTS_MAX], ok_of[UPD_SLOTS_MAX];
static uint8_t live_sec = 0xFFu;               /* the sector coming into the last slot (at or past protect) */
static uint8_t streaming, ask;
static uint8_t mem_sec;                        /* 'R': the sector going out, from the last slot, and how far it is */
static volatile uint16_t mem_o = 4096u;
static uint8_t *slot(uint32_t s);
#define MEM_OK(s) (((s) >= 0x93u && (s) < 0xE0u) || ((s) >= 0xE5u && (s) < 0xFFu))
#define SEC_OK(s) ((s) < UPD_SECS || MEM_OK(s))
#define SEC_OFF(s) ((s) < UPD_SECS ? UPD_LO + (s) * 4096u : (s) * 4096u)

/* ---- the stack's hooks */
BLE_API int ble_app_midi_peek(uint32_t *pkt, uint32_t *t_ms) { (void)pkt, (void)t_ms; return 0; }
BLE_API void ble_app_midi_pop(void) {}
BLE_API void ble_app_midi_in(uint32_t pkt, uint16_t ts, uint16_t last_ts) { (void)pkt, (void)ts, (void)last_ts; }
BLE_API void ble_app_state(void) { info.link = (uint8_t)ble_connected(); if (!info.link) mem_o = 4096u; }

BLE_API void ble_app_raw_in(const uint8_t *p, uint16_t n)
{
    uint32_t w = rx_w, i;
    if (!rx || !n || UPD_RING - (w - rx_r) < n + 2u) { info.lost++; return; }
    rx[w++ & (UPD_RING - 1u)] = (uint8_t)n;
    rx[w++ & (UPD_RING - 1u)] = (uint8_t)(n >> 8);
    for (i = 0; i < n; i++) rx[w++ & (UPD_RING - 1u)] = p[i];
    __asm__ volatile("" ::: "memory");
    rx_w = w;
}

BLE_API uint16_t ble_app_raw_out(uint8_t *p, uint16_t cap)
{
    uint32_t r = tx_r, n, i;
    if (r == tx_w) {                           /* (nothing to answer: the sector asked, a piece a notification) */
        uint32_t o = mem_o;
        const uint8_t *s;
        if (o >= 4096u || cap < 5u) return 0;
        n = cap - 4u;
        if (n > 4096u - o) n = 4096u - o;
        s = slot(info.slots - 1u) + o;
        p[0] = 'r'; p[1] = mem_sec; p[2] = (uint8_t)o; p[3] = (uint8_t)(o >> 8);
        for (i = 0; i < n; i++) p[4u + i] = s[i];
        mem_o = (uint16_t)(o + n);
        return (uint16_t)(4u + n);
    }
    n = tx_len[r % TXN];
    if (n > cap) n = cap;
    for (i = 0; i < n; i++) p[i] = tx[r % TXN][i];
    __asm__ volatile("" ::: "memory");
    tx_r = r + 1u;
    return (uint16_t)n;
}

static void send(const uint8_t *p, uint32_t n)
{
    uint32_t w = tx_w, i;
    if (w - tx_r >= TXN || n > 64u) return;
    for (i = 0; i < n; i++) tx[w % TXN][i] = p[i];
    tx_len[w % TXN] = (uint8_t)n;
    __asm__ volatile("" ::: "memory");
    tx_w = w + 1u;
}
void upd_say(uint8_t c) { send(&c, 1); }

/* ---- CRC-32 (zlib's), a nibble at a time */
static const uint32_t CRCT[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu};
static uint32_t crc32(uint32_t c, const uint8_t *p, uint32_t n)
{
    while (n--) {
        c ^= *p++;
        c = (c >> 4) ^ CRCT[c & 15u];
        c = (c >> 4) ^ CRCT[c & 15u];
    }
    return c;
}

static inline uint32_t irq_off(void) { __asm__ volatile("cli" ::: "memory"); return 0; }
static inline void irq_on(void) { __asm__ volatile("csync\n\tsti" ::: "memory"); }

static uint32_t flash_crc(uint32_t sec)        /* a sector as it is (the app area's raw: encrypted) */
{
    uint8_t *b = rx + UPD_RING;                /* (scratch: 256 bytes) */
    uint32_t c = 0xFFFFFFFFu, o;
    for (o = 0; o < 4096u; o += 256u) {
        irq_off();
        (void)hw.read(SEC_OFF(sec) + o, b, 256u);
        irq_on();
        c = crc32(c, b, 256u);
    }
    return ~c;
}

/* ---- the RAM the sectors wait in: slot s; the last slot takes the sector being written now */
static uint8_t *slot(uint32_t s)
{
    uint32_t i, n, k;
    for (i = 0; i < UPD_AREAS && hw.mem[i]; i++) {
        uint8_t *m = hw.mem[i];
        n = hw.len[i];
        if (!i) { m += UPD_RING + UPD_SCRATCH; n -= UPD_RING + UPD_SCRATCH; }
        k = n / 4096u;
        if (s < k) return m + s * 4096u;
        s -= k;
    }
    return 0;
}

static int write_now(uint32_t sec, const uint8_t *src)   /* one sector at or past protect: 0 written and read back */
{
    uint8_t *chk = rx + UPD_RING;
    uint32_t off = SEC_OFF(sec), took, p, i, tries;
    for (tries = 0; tries < 3u; tries++) {
        int bad = 0;
        fm1_wdt_feed();
        irq_off();
        if (hw.erase(off, &took)) bad = 1;
        irq_on();
        for (p = 0; p < 4096u && !bad; p += 256u) {
            irq_off();
            if (hw.prog(off + p, src + p, 256u, &took)) bad = 1;
            irq_on();
        }
        for (p = 0; p < 4096u && !bad; p += 256u) {
            irq_off();
            (void)hw.read(off + p, chk, 256u);
            irq_on();
            for (i = 0; i < 256u; i++) if (chk[i] != src[p + i]) bad = 1;
        }
        if (!bad) return 0;
    }
    return -1;
}

/* ---- the frames */
static void frame(const uint8_t *p, uint32_t n)
{
    uint8_t r[64];
    uint32_t sec = n > 1u ? p[1] : 0xFFu;
    switch (p[0]) {
    case 'H': {
        uint16_t m = ble_att_mtu();
        r[0] = 'h'; r[1] = 2; r[2] = (uint8_t)info.slots; r[3] = (uint8_t)m; r[4] = (uint8_t)(m >> 8);
        r[5] = (uint8_t)info.protect; r[6] = streaming; r[7] = 1;   /* (the memory too) */
        send(r, 8);
        return;
    }
    case 'T': {
        uint32_t cnt, i, c, room = (uint32_t)(ble_att_mtu() - 3u - 3u) / 4u;
        if (n < 3u) return;
        cnt = p[2];
        if (room > 15u) room = 15u;
        if (cnt > room) cnt = room;
        for (i = 0; i < cnt; i++) if (!SEC_OK(sec + i)) cnt = i;
        r[0] = 't'; r[1] = (uint8_t)sec; r[2] = (uint8_t)cnt;
        for (i = 0; i < cnt; i++) {
            c = flash_crc(sec + i);
            r[3 + 4 * i] = (uint8_t)c; r[4 + 4 * i] = (uint8_t)(c >> 8);
            r[5 + 4 * i] = (uint8_t)(c >> 16); r[6 + 4 * i] = (uint8_t)(c >> 24);
        }
        send(r, 3u + 4u * cnt);
        return;
    }
    case 'G':                                  /* n sectors, k of them kept: PLAY asked on the FM-1 (streaming: go) */
        if (n < 3u) return;
        info.want = p[1];
        if (p[2] + 1u > info.slots) { r[0] = 'g'; r[1] = 0; send(r, 2); return; }
        if (streaming) { r[0] = 'g'; r[1] = 1; send(r, 2); return; }
        ask = 1;
        info.st = UPD_ASK;
        return;
    case 'R': {                                /* (never beside an install: the slot is its) */
        uint8_t *d = slot(info.slots - 1u);
        uint32_t o;
        if (!MEM_OK(sec) || streaming) return;
        mem_o = 4096u;
        for (o = 0; o < 4096u; o += 256u) {
            irq_off();
            (void)hw.read(sec * 4096u + o, d + o, 256u);
            irq_on();
        }
        mem_sec = (uint8_t)sec;
        __asm__ volatile("" ::: "memory");
        mem_o = 0;
        return;
    }
    case 'B':
        if (!SEC_OK(sec) || !streaming) return;
        if (sec >= info.protect) { live_sec = (uint8_t)sec; return; }
        if (!slot_of[sec]) {
            if (info.n_staged + 1u >= info.slots) return;
            sec_of[info.n_staged] = (uint8_t)sec;
            ok_of[info.n_staged] = 0;
            slot_of[sec] = (uint8_t)(++info.n_staged);
        } else if (ok_of[slot_of[sec] - 1u]) {
            ok_of[slot_of[sec] - 1u] = 0;
            info.n_ok--;
            info.done--;
        }
        return;
    case 'D': {
        uint32_t off, i, s;
        uint8_t *d;
        if (n < 4u || !SEC_OK(sec) || !streaming) return;
        if (sec >= info.protect) { if (sec != live_sec) return; s = info.slots - 1u; }
        else { if (!slot_of[sec]) return; s = slot_of[sec] - 1u; }
        off = (uint32_t)p[2] | (uint32_t)p[3] << 8;
        if (off + (n - 4u) > 4096u) return;
        d = slot(s) + off;
        for (i = 4; i < n; i++) *d++ = p[i];
        info.bytes += n - 4u;
        return;
    }
    case 'E': {
        uint32_t want, s, ok;
        if (n < 6u || !SEC_OK(sec) || !streaming) return;
        want = (uint32_t)p[2] | (uint32_t)p[3] << 8 | (uint32_t)p[4] << 16 | (uint32_t)p[5] << 24;
        r[0] = 'e'; r[1] = (uint8_t)sec;
        if (sec >= info.protect) {
            if (sec != live_sec) return;
            s = info.slots - 1u;
            ok = ~crc32(0xFFFFFFFFu, slot(s), 4096u) == want;
            if (ok) {
                ok = write_now(sec, slot(s)) ? 2u : 1u;
                if (ok == 1u) info.done++;
            }
            live_sec = 0xFFu;
        } else {
            if (!slot_of[sec]) return;
            s = slot_of[sec] - 1u;
            ok = ~crc32(0xFFFFFFFFu, slot(s), 4096u) == want;
            if (ok && !ok_of[s]) { ok_of[s] = 1; info.n_ok++; info.done++; }
        }
        r[2] = (uint8_t)ok;
        send(r, 3);
        return;
    }
    case 'C':
        r[0] = 'c';
        r[1] = (uint8_t)(streaming && info.n_ok == info.n_staged);
        send(r, 2);
        if (r[1]) {                            /* the kept sectors (the head, this unit) from RAM code, then the reset */
            struct upd_job *job = (struct upd_job *)(void *)(rx + UPD_RING + 1024u);
            uint32_t k, t0 = fm1_ticks();
            while ((uint32_t)(fm1_ticks() - t0) < 200u * 1000u * FM1_TICKS_PER_US) fm1_wdt_feed();   /* ('c' out) */
            for (k = 0; k < info.n_staged; k++) {
                job[k].off = UPD_LO + (uint32_t)sec_of[k] * 4096u;
                job[k].src = slot(k);
            }
            irq_off();
            hw.finish(job, info.n_staged, rx + UPD_RING);
        }
        return;
    }
}

void upd_service(void)
{
    uint8_t *f = rx + UPD_RING + 256u;         /* (scratch: 260 bytes) */
    while (rx_r != rx_w) {
        uint32_t r = rx_r, n, i;
        n = rx[r & (UPD_RING - 1u)] | (uint32_t)rx[(r + 1u) & (UPD_RING - 1u)] << 8;
        r += 2u;
        for (i = 0; i < n; i++, r++)
            if (i < 260u) f[i] = rx[r & (UPD_RING - 1u)];
        __asm__ volatile("" ::: "memory");
        rx_r = r;
        if (n && n <= 260u) frame(f, n);
    }
}

const struct upd_info *upd_get(void) { return &info; }

const char *upd_name(void)
{
    static char b[32];
    const uint8_t *v;
    uint32_t k, l = ble_gap_name(&v);
    for (k = 0; k < l && k < 31u; k++) b[k] = (char)v[k];
    b[k] = 0;
    return b;
}

void upd_ble_start(const struct upd_hw *h, const uint8_t addr[6], const void *trims)
{
    uint32_t i, c = 0;
    hw = *h;
    rx = hw.mem[0];
    for (i = 0; i < UPD_AREAS && hw.mem[i]; i++) c += (i ? hw.len[i] : hw.len[i] - UPD_RING - UPD_SCRATCH) / 4096u;
    info.slots = c > UPD_SLOTS_MAX ? UPD_SLOTS_MAX : c;
    info.protect = ((uint32_t)(uintptr_t)_upd_hi - 0x02000000u + 4095u) >> 12;
    {
        /* no trims given: the SDK board's values for the three constant records (fm1-base RF-CALIBRATION.md §3.1,
         * §3.3, §3.4), as Bluetooth audio's (this unit's start-up replays them as they are: as NUAGE 0.8 ran) */
        static const struct ble_rf_trims SDK_TRIMS = {{0x0B, 0x0B}, {1, 7, 4, 7, 11, 1, 7}, {0}, {0}};
        uint8_t a[6];
        if (addr) for (i = 0; i < 6u; i++) a[i] = addr[i];
        else (void)ble_hw_addr(a);             /* (none kept: a random static address) */
        ble_init(a, 1);
        ble_hw_wl82_attach();                  /* the two vectors, held */
        ble_hw_wl82_start(trims ? (const struct ble_rf_trims *)trims : &SDK_TRIMS);
    }
    ble_enable(1);
}

void upd_ble_irqs(int on) { fm1_ble_irqs_hold(!on); }

/* ---- the screen while it writes: only this unit's code, straight to the panel (a bar, a link mark) */
static uint16_t px[64] __attribute__((section(".bt_bss")));
static void fill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t c)
{
    uint8_t a[4];
    uint32_t n = w * h, i;
    uint16_t be = (uint16_t)(c << 8 | c >> 8);
    for (i = 0; i < 64u; i++) px[i] = be;
    fm1_lcd_send_cmd(0x2A); fm1_lcd_wait(); fm1_lcd_deselect();
    a[0] = (uint8_t)(x >> 8); a[1] = (uint8_t)x; a[2] = (uint8_t)((x + w - 1u) >> 8); a[3] = (uint8_t)(x + w - 1u);
    fm1_lcd_send_data(a, 4); fm1_lcd_wait(); fm1_lcd_deselect();
    fm1_lcd_send_cmd(0x2B); fm1_lcd_wait(); fm1_lcd_deselect();
    a[0] = (uint8_t)(y >> 8); a[1] = (uint8_t)y; a[2] = (uint8_t)((y + h - 1u) >> 8); a[3] = (uint8_t)(y + h - 1u);
    fm1_lcd_send_data(a, 4); fm1_lcd_wait(); fm1_lcd_deselect();
    fm1_lcd_send_cmd(0x2C); fm1_lcd_wait(); fm1_lcd_deselect();
    while (n) {
        uint32_t k = n > 64u ? 64u : n;
        fm1_lcd_send_data(px, k * 2u); fm1_lcd_wait();
        n -= k;
    }
    fm1_lcd_deselect();
}

void upd_stream(void)
{
    uint32_t last = 0, shown = 0xFFFFFFFFu, link = 2;
    uint8_t g[2] = {'g', 1};
    streaming = 1;
    ask = 0;
    info.st = UPD_STREAM;
    send(g, 2);
    fill(20, 150, 200, 14, 0x4208);            /* the bar's ground */
    for (;;) {
        uint32_t m = fm1_ticks() / (1000u * FM1_TICKS_PER_US);
        fm1_wdt_feed();
        upd_service();
        if (m - last >= 200u) {
            uint32_t w = info.want ? 200u * info.done / info.want : 0u;
            last = m;
            if (w > 200u) w = 200u;
            if (w != shown) { if (w) fill(20, 150, w, 14, 0xFFFFu); shown = w; }
            if (info.link != link) { link = info.link; fill(112, 180, 16, 16, link ? 0x07E0u : 0xF800u); }
        }
    }
}
__asm__(".set memcpy, upd_memcpy\n\t.set memset, upd_memset\n\t.set memmove, upd_memmove");
