/* SPDX-License-Identifier: GPL-3.0-only */
/* NUAGE: the firmware update from a phone over Bluetooth LE (included by fm1_bta.c).
 *
 * A boot of its own (UPDATE on the Bluetooth page: a mark in .noinit, a reset): no sound, no USB; the radio runs
 * Optimist's own BLE stack (firmware/bt/ble, route C, verified on an FM-1 there) as a peripheral "NUAGE XXXX"
 * ("PLAYLOOP XXXX"). The
 * BLE-MIDI characteristic is a plain byte pipe (BLE_RAW_PIPE): a web page (Web Bluetooth) writes frames, the FM-1
 * answers in notifications.
 *
 * The page holds the new package's flash.bin; the app area [0x4000, 0x93000) is 143 sectors of 4 KiB, stored raw
 * (SFC-encrypted, as flash.bin has them). The page asks for the CRC-32 of the sectors on the FM-1, sends only the
 * sectors that differ, each checked; they wait in RAM (the sound's pool, unused in this boot). PLAY on the FM-1 then
 * writes them from RAM code (nothing runs from the flash while it is written), checks each, and resets.
 *
 * Frames, page -> FM-1 (one write each):
 *   'H'                          hello                    -> 'h' 1 slots mtu_lo mtu_hi
 *   'T' first count              CRC-32 of sectors        -> 't' first count crc32 x count (LE)
 *   'B' sec                      a sector begins (its slot)
 *   'D' sec off_lo off_hi data   bytes of it
 *   'E' sec crc32                its end                  -> 'e' sec ok(1/0)
 *   'C' n                        n sectors sent, all      -> 'c' ok (1: PLAY on the FM-1 writes them)
 *   'X'                          forget everything        -> 'x'
 * FM-1 -> page, by itself: 'w' (writing now: the link goes), 'q' (cancelled on the FM-1). */

/* The firmware that includes this gives, before it: UPD_NAME ("NUAGE"), UPD_GFX_RESET() (the canvas back to plain
 * two colours), and upd_mem(i, &n): the i-th RAM area free in this boot (its bytes in n; 0: no more), the first at
 * least 16 KB: the received frames and the main loop's work buffers, then the sectors */
#define UPD_MAGIC 0x55504431u                  /* "UPD1" */
#define UPD_LO 0x4000u
#define UPD_SECS 143u                          /* (0x93000 - 0x4000) / 4096 */
#define UPD_RING 8192u                         /* the received frames, at the start of the pool's sound buffer */
#define UPD_SCRATCH 2048u                      /* then the main loop's work buffers (the RAM is full) */
#define UPD_SLOTS_MAX 120u                     /* (the slot numbers are bytes) */

static volatile uint32_t upd_flag __attribute__((section(".noinit")));

/* ---- the stack (static here: BLE_API), its driver, the MIDI hooks it still names */
#undef BLE_API
#define BLE_API static
#include "../bt/ble/ble_stack.c"

static volatile uint8_t upd_link;              /* connected (ble_app_state) */
BLE_API int ble_app_midi_peek(uint32_t *pkt, uint32_t *t_ms) { (void)pkt, (void)t_ms; return 0; }
BLE_API void ble_app_midi_pop(void) {}
BLE_API void ble_app_midi_in(uint32_t pkt, uint16_t ts, uint16_t last_ts) { (void)pkt, (void)ts, (void)last_ts; }
BLE_API void ble_app_state(void) { upd_link = (uint8_t)ble_connected(); }

/* ---- the pipe: received frames (the BLE interrupts write, the main loop reads), replies (the other way) */
static uint8_t *upd_rx;                        /* UPD_RING bytes: [len lo, len hi, bytes..] */
static volatile uint32_t upd_rx_w, upd_rx_r, upd_rx_lost;
#define UPD_TXN 4u
static uint8_t upd_tx[UPD_TXN][64], upd_tx_len[UPD_TXN];
static volatile uint32_t upd_tx_w, upd_tx_r;

BLE_API void ble_app_raw_in(const uint8_t *p, uint16_t n)
{
    uint32_t w = upd_rx_w, i;
    if (!upd_rx || !n || UPD_RING - (w - upd_rx_r) < n + 2u) { upd_rx_lost++; return; }
    upd_rx[w++ & (UPD_RING - 1u)] = (uint8_t)n;
    upd_rx[w++ & (UPD_RING - 1u)] = (uint8_t)(n >> 8);
    for (i = 0; i < n; i++) upd_rx[w++ & (UPD_RING - 1u)] = p[i];
    __asm__ volatile("" ::: "memory");
    upd_rx_w = w;
}

BLE_API uint16_t ble_app_raw_out(uint8_t *p, uint16_t cap)
{
    uint32_t r = upd_tx_r, n, i;
    if (r == upd_tx_w) return 0;
    n = upd_tx_len[r % UPD_TXN];
    if (n > cap) n = cap;
    for (i = 0; i < n; i++) p[i] = upd_tx[r % UPD_TXN][i];
    __asm__ volatile("" ::: "memory");
    upd_tx_r = r + 1u;
    return (uint16_t)n;
}

static void upd_send(const uint8_t *p, uint32_t n)
{
    uint32_t w = upd_tx_w, i;
    if (w - upd_tx_r >= UPD_TXN || n > 64u) return;
    for (i = 0; i < n; i++) upd_tx[w % UPD_TXN][i] = p[i];
    upd_tx_len[w % UPD_TXN] = (uint8_t)n;
    __asm__ volatile("" ::: "memory");
    upd_tx_w = w + 1u;
}

/* ---- CRC-32 (zlib's), a nibble at a time */
static const uint32_t UPD_CRCT[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu};
static uint32_t upd_crc(uint32_t c, const uint8_t *p, uint32_t n)
{
    while (n--) {
        c ^= *p++;
        c = (c >> 4) ^ UPD_CRCT[c & 15u];
        c = (c >> 4) ^ UPD_CRCT[c & 15u];
    }
    return c;
}

static uint32_t upd_flash_crc(uint32_t sec)    /* a sector of the app area as it is (raw: encrypted) */
{
    uint8_t *b = upd_rx + UPD_RING;            /* (scratch: 256 bytes) */
    uint32_t c = 0xFFFFFFFFu, o;
    for (o = 0; o < 4096u; o += 256u) {
        uint32_t f = irq_save();
        (void)FL_FAR(fl_read_ram)(UPD_LO + sec * 4096u + o, b, 256u);
        irq_restore(f);
        c = upd_crc(c, b, 256u);
    }
    return ~c;
}

/* ---- the sectors waiting in RAM */
static struct {
    uint8_t st;                                /* UPD_* */
    uint8_t n;                                 /* slots used */
    uint8_t slot_of[UPD_SECS];                 /* sector -> slot + 1 (0: none) */
    uint8_t sec_of[UPD_SLOTS_MAX], ok[UPD_SLOTS_MAX];
    uint8_t n_ok;
    uint32_t bytes;
    char msg[40];
} upd;
enum { UPD_WAIT, UPD_RECV, UPD_READY, UPD_FAIL };
static uint32_t upd_nslots;
static uint8_t *upd_slot(uint32_t s)           /* slot s: the first area after the frames and the scratch, then the others */
{
    uint32_t i, n, k;
    uint8_t *m;
    for (i = 0; (m = upd_mem((int)i, &n)) != 0; i++) {
        if (!i) { m += UPD_RING + UPD_SCRATCH; n -= UPD_RING + UPD_SCRATCH; }
        k = n / 4096u;
        if (s < k) return m + s * 4096u;
        s -= k;
    }
    return 0;
}
static uint32_t upd_count_slots(void)
{
    uint32_t i, n, c = 0;
    uint8_t *m;
    for (i = 0; (m = upd_mem((int)i, &n)) != 0; i++) c += (i ? n : n - UPD_RING - UPD_SCRATCH) / 4096u;
    return c > UPD_SLOTS_MAX ? UPD_SLOTS_MAX : c;
}

static void upd_forget(void)
{
    uint32_t i;
    for (i = 0; i < UPD_SECS; i++) upd.slot_of[i] = 0;
    upd.n = upd.n_ok = 0;
    upd.bytes = 0;
    upd.st = UPD_WAIT;
}

static void upd_frame(const uint8_t *p, uint32_t n)
{
    uint8_t r[64];
    uint32_t sec = n > 1u ? p[1] : 0xFFu;
    switch (p[0]) {
    case 'H': {
        uint16_t m = ble_att_mtu();
        r[0] = 'h'; r[1] = 1; r[2] = (uint8_t)upd_nslots; r[3] = (uint8_t)m; r[4] = (uint8_t)(m >> 8);
        upd_send(r, 5);
        return;
    }
    case 'T': {
        uint32_t cnt, i, c, room = (uint32_t)(ble_att_mtu() - 3u - 3u) / 4u;
        if (n < 3u) return;
        cnt = p[2];
        if (room > 15u) room = 15u;
        if (cnt > room) cnt = room;
        if (sec + cnt > UPD_SECS) cnt = sec < UPD_SECS ? UPD_SECS - sec : 0;
        r[0] = 't'; r[1] = (uint8_t)sec; r[2] = (uint8_t)cnt;
        for (i = 0; i < cnt; i++) {
            c = upd_flash_crc(sec + i);
            r[3 + 4 * i] = (uint8_t)c; r[4 + 4 * i] = (uint8_t)(c >> 8);
            r[5 + 4 * i] = (uint8_t)(c >> 16); r[6 + 4 * i] = (uint8_t)(c >> 24);
        }
        upd_send(r, 3u + 4u * cnt);
        return;
    }
    case 'B':
        if (sec >= UPD_SECS || upd.st == UPD_READY) return;
        if (!upd.slot_of[sec]) {
            if (upd.n >= upd_nslots) { upd.st = UPD_FAIL; g_fmt(upd.msg, sizeof upd.msg, "TOO BIG"); return; }
            upd.sec_of[upd.n] = (uint8_t)sec;
            upd.ok[upd.n] = 0;
            upd.slot_of[sec] = (uint8_t)(++upd.n);
        } else if (upd.ok[upd.slot_of[sec] - 1u]) {
            upd.ok[upd.slot_of[sec] - 1u] = 0;
            upd.n_ok--;
        }
        upd.st = UPD_RECV;
        return;
    case 'D': {
        uint32_t off, i;
        uint8_t *d;
        if (n < 4u || sec >= UPD_SECS || !upd.slot_of[sec]) return;
        off = (uint32_t)p[2] | (uint32_t)p[3] << 8;
        if (off + (n - 4u) > 4096u) return;
        d = upd_slot(upd.slot_of[sec] - 1u) + off;
        for (i = 4; i < n; i++) *d++ = p[i];
        upd.bytes += n - 4u;
        return;
    }
    case 'E': {
        uint32_t want, s, ok;
        if (n < 6u || sec >= UPD_SECS || !upd.slot_of[sec]) return;
        s = upd.slot_of[sec] - 1u;
        want = (uint32_t)p[2] | (uint32_t)p[3] << 8 | (uint32_t)p[4] << 16 | (uint32_t)p[5] << 24;
        ok = ~upd_crc(0xFFFFFFFFu, upd_slot(s), 4096u) == want;
        if (ok && !upd.ok[s]) { upd.ok[s] = 1; upd.n_ok++; }
        r[0] = 'e'; r[1] = (uint8_t)sec; r[2] = (uint8_t)ok;
        upd_send(r, 3);
        return;
    }
    case 'C':
        r[0] = 'c';
        r[1] = (uint8_t)(n >= 2u && p[1] == upd.n && upd.n && upd.n_ok == upd.n);
        if (r[1]) upd.st = UPD_READY;
        upd_send(r, 2);
        return;
    case 'X':
        upd_forget();
        r[0] = 'x';
        upd_send(r, 1);
        return;
    }
}

static void upd_rx_service(void)
{
    uint8_t *f = upd_rx + UPD_RING + 256u;     /* (scratch: 260 bytes) */
    while (upd_rx_r != upd_rx_w) {
        uint32_t r = upd_rx_r, n, i;
        n = upd_rx[r & (UPD_RING - 1u)] | (uint32_t)upd_rx[(r + 1u) & (UPD_RING - 1u)] << 8;
        r += 2u;
        for (i = 0; i < n; i++, r++)
            if (i < 260u) f[i] = upd_rx[r & (UPD_RING - 1u)];
        __asm__ volatile("" ::: "memory");
        upd_rx_r = r;
        if (n && n <= 260u) upd_frame(f, n);
    }
}

/* ---- the write: RAM code only, the interrupts off, the flash out of XIP from the first erase to the reset */
struct upd_job { uint32_t off; const uint8_t *src; };
FM1_INLINE void upd_reboot_inl(void)           /* fm1_reboot: P33 "or" PR_PWR, 0x10 */
{
    FM1_P33_CON &= ~(1u << 8);
    FM1_P33_CON |= 1u << 0;
    fm1__p33_xfer_inl((uint8_t)((1u << 5) | ((FM1_P3_PR_PWR >> 8) & 3u)));
    fm1__p33_xfer_inl((uint8_t)FM1_P3_PR_PWR);
    fm1__p33_xfer_inl(0x10);
    FM1_P33_CON &= ~((1u << 0) | (1u << 8));
}
static RAMFN void upd_write_ram(const struct upd_job *job, uint32_t n)
{
    fl_saved_t s;
    uint32_t j, took;
    if (fl_enter(&s)) return;                  /* (continuous-read XIP: nothing done, back to the caller) */
    for (j = 0; j < n; j++) {
        uint32_t off = job[j].off, tries, p, i;
        const uint8_t *src = job[j].src;
        if (off < 0x4000u || off >= 0x93000u || (off & 0xFFFu)) continue;
        for (tries = 0; tries < 3u; tries++) {
            int bad = 0;
            fm1_wdt_feed_inl();
            fl_wren();
            fl_cs(0); fl_tx(0x20); fl_addr(off); fl_cs(1);
            (void)fl_wait_ready(500000u, &took);
            for (p = 0; p < 4096u; p += 256u) {
                fl_wren();
                fl_cs(0); fl_tx(0x02); fl_addr(off + p);
                for (i = 0; i < 256u; i++) fl_tx(src[p + i]);
                fl_cs(1);
                (void)fl_wait_ready(10000u, &took);
            }
            fm1_wdt_feed_inl();
            fl_cs(0); fl_tx(0x0B); fl_addr(off); fl_tx(0xFF);
            for (i = 0; i < 4096u; i++) if (fl_rx() != src[i]) bad = 1;
            fl_cs(1);
            if (!bad) break;
        }
    }
    fm1_busy_us_inl(20000u);
    upd_reboot_inl();
    for (;;) ;                                 /* (the watchdog, if the reset did not come) */
}

static void upd_write(void)
{
    struct upd_job *job = (struct upd_job *)(void *)(upd_rx + UPD_RING + 1024u);   /* (scratch: 8 bytes a slot) */
    uint32_t s, k = 0, sec;
    for (sec = 0; sec < UPD_SECS; sec++)       /* in address order; the app area's head sector last */
        if (sec && (s = upd.slot_of[sec]) != 0u) { job[k].off = UPD_LO + sec * 4096u; job[k].src = upd_slot(s - 1u); k++; }
    if ((s = upd.slot_of[0]) != 0u) { job[k].off = UPD_LO; job[k].src = upd_slot(s - 1u); k++; }
    __asm__ volatile("cli" ::: "memory");
    FL_FAR(upd_write_ram)(job, k);
    __asm__ volatile("csync\n\tsti" ::: "memory");   /* (only if the flash could not be taken: nothing written) */
}

/* ---- the screen */
static void upd_draw(uint32_t ms)
{
    char b[44];
    g_clear(C_INK);
    g_caps(UPD_NAME " UPDATE", 8, 8, 3, C_PAPER);
    g_caps("BLUETOOTH LE  V" PL_VERSION, 8, 40, 2, C_PAPER);
    {
        const uint8_t *v;
        uint32_t k, l = ble_gap_name(&v);
        b[0] = 'N'; b[1] = 'A'; b[2] = 'M'; b[3] = 'E'; b[4] = ' ';
        for (k = 0; k < l && k < 30u; k++) b[5 + k] = (char)v[k];
        b[5 + k] = 0;
        g_caps(b, 8, 64, 2, C_PAPER);
    }
    g_caps(upd_link ? "PHONE CONNECTED" : ((ms / 500u) & 1u) ? "WAITING FOR THE PHONE" : "", 8, 92, 2, C_PAPER);
    if (upd.n) {
        g_fmt(b, sizeof b, "SECTORS %d / %d OK", (int)upd.n_ok, (int)upd.n);
        g_caps(b, 8, 124, 2, C_PAPER);
        g_fmt(b, sizeof b, "%d KB IN", (int)(upd.bytes / 1024u));
        g_caps(b, 8, 144, 2, C_PAPER);
    }
    if (upd_rx_lost) { g_fmt(b, sizeof b, "LOST %d", (int)upd_rx_lost); g_caps(b, 8, 164, 2, C_PAPER); }
    if (upd.st == UPD_READY) {
        g_caps("PLAY: INSTALL", 8, 188, 3, C_PAPER);
    } else if (upd.st == UPD_FAIL) {
        g_caps(upd.msg, 8, 188, 3, C_PAPER);
    }
    g_caps("HOME: BACK TO " UPD_NAME, 8, 220, 2, C_PAPER);
}

static void upd_main(void)
{
    uint8_t a[6];
    uint32_t last = 0, prev = 0, i;
    {
        uint32_t f = irq_save(), id = FL_FAR(fl_jedec_ram)();
        flash_ok = id == 0x856014u || id == 0xB36014u;
        irq_restore(f);
    }
    lcd_init();
    lcd_solid(0x0000);
    fm1_lcd_backlight(1);
    fm1_input_init();
    UPD_GFX_RESET();
    bootguard.pending = 0;                     /* (this boot is not a loop: HOME or a power-off ends it) */
    {
        uint32_t n0;
        upd_rx = upd_mem(0, &n0);
        upd_nslots = upd_count_slots();
    }
    upd_forget();
    if (flash_ok) gb_load();                   /* our BR/EDR address: the LE one is made from it, the same each time */
    if (bta.own_set) {
        for (i = 0; i < 6u; i++) a[i] = bta.own[i];
        a[5] |= 0xC0u;                         /* a random static address */
    } else
        (void)ble_hw_addr(a);
    ble_init(a, 1);
    ble_hw_wl82_attach();                      /* the two vectors, held */
    {
        struct ble_rf_trims t;
        (void)gb_trims(&t);
        ble_hw_wl82_start(&t);                 /* the radio (our calibration, as Bluetooth audio's) and the baseband */
    }
    ble_enable(1);
    fm1_guard_lock_top();
    fm1_irq_enable_all();
    fm1_ble_irqs_hold(0);
    for (;;) {
        uint32_t m = (uint32_t)(fm1_ticks() / (1000u * FM1_TICKS_PER_US)), b, down;
        fm1_wdt_feed();
        upd_rx_service();
        fm1_input_scan();
        b = fm1_in.buttons;
        down = b & ~prev;
        prev = b;
        if ((down >> PANEL_BTN[B_HOME]) & 1u) {
            uint8_t q = 'q';
            upd_send(&q, 1);
            fm1_delay_ms(100);
            fm1_reboot();
        }
        if (((down >> PANEL_BTN[B_PLAY]) & 1u) && upd.st == UPD_READY) {
            uint8_t w = 'w';
            upd_send(&w, 1);
            g_clear(C_INK);
            g_caps("INSTALLING", 8, 80, 3, C_PAPER);
            g_caps("DON'T TURN OFF", 8, 120, 2, C_PAPER);
            g_caps("IT RESTARTS BY ITSELF", 8, 144, 2, C_PAPER);
            lcd_full = 1;
            lcd_flush();
            fm1_delay_ms(150);                 /* (the 'w' out) */
            upd_write();
            upd.st = UPD_FAIL;
            g_fmt(upd.msg, sizeof upd.msg, "FLASH BUSY");
        }
        lcd_pump();
        if (m - last >= 100u && lcd_idle()) {
            last = m;
            upd_draw(m);
            lcd_begin();
        }
    }
}

void plat_upd_enter(void)                      /* the Bluetooth page: reset into the update */
{
    fm1_audio_stop();
    UPD_GFX_RESET();
    g_clear(C_INK);
    g_caps("UPDATE", 8, 100, 3, C_PAPER);
    g_caps("BLUETOOTH LE", 8, 132, 2, C_PAPER);
    lcd_full = 1;
    lcd_flush();
    upd_flag = UPD_MAGIC;
    bootguard.pending = 0;
    fm1_delay_ms(30);
    fm1_reboot();
}
