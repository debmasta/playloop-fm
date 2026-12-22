/* SPDX-License-Identifier: GPL-3.0-only */
/* The update from a phone over Bluetooth LE, the firmware's side (included by fm1_bta.c): the boot of its own, the
 * screen and the keys until the install starts. What keeps running while the flash is written over (the radio, the
 * stack, the frames, the writes) is upd_ble.c, a unit the linker puts first in the flash; this side hands it the
 * flash driver's RAM functions, the free RAM, and the write of the last sectors (RAM code, then a reset).
 *
 * The firmware that includes this gives, before it: UPD_NAME ("NUAGE"), UPD_GFX_RESET() (the canvas back to plain
 * two colours), and upd_mem(i, &n): the i-th RAM area free in this boot (its bytes in n; 0: no more), the first at
 * least 16 KB. */
#include "upd_ble.h"

volatile uint32_t upd_flag __attribute__((section(".noinit")));

/* ---- the last sectors (the head, upd_ble.c's own): RAM code only, the interrupts off, then the reset */
FM1_INLINE void upd_reboot_inl(void)           /* fm1_reboot: P33 "or" PR_PWR, 0x10 */
{
    FM1_P33_CON &= ~(1u << 8);
    FM1_P33_CON |= 1u << 0;
    fm1__p33_xfer_inl((uint8_t)((1u << 5) | ((FM1_P3_PR_PWR >> 8) & 3u)));
    fm1__p33_xfer_inl((uint8_t)FM1_P3_PR_PWR);
    fm1__p33_xfer_inl(0x10);
    FM1_P33_CON &= ~((1u << 0) | (1u << 8));
}
static RAMFN void upd_write_ram(const struct upd_job *job, uint32_t n, uint8_t *chk)
{
    uint32_t j, took;
    fl_app_open = 1;                           /* (the RAM driver may write the app area: playloop.c FL_RANGE_OK) */
    for (j = 0; j < n; j++) {
        uint32_t off = job[j].off, tries, p, i;
        const uint8_t *src = job[j].src;
        for (tries = 0; tries < 3u; tries++) {
            int bad = 0;
            fm1_wdt_feed_inl();
            if (fl_erase4k_ram(off, &took)) bad = 1;
            for (p = 0; p < 4096u && !bad; p += 256u)
                if (fl_prog_ram(off + p, src + p, 256u, &took)) bad = 1;
            fm1_wdt_feed_inl();
            for (p = 0; p < 4096u && !bad; p += 256u) {
                (void)fl_read_ram(off + p, chk, 256u);
                for (i = 0; i < 256u; i++) if (chk[i] != src[p + i]) bad = 1;
            }
            if (!bad) break;
        }
    }
    fm1_busy_us_inl(20000u);
    upd_reboot_inl();
    for (;;) ;                                 /* (the watchdog, if the reset did not come) */
}

/* ---- the screen */
static void upd_draw(uint32_t ms)
{
    const struct upd_info *u = upd_get();
    char b[44];
    g_clear(C_INK);
    g_caps(UPD_NAME " UPDATE", 8, 8, 3, C_PAPER);
    g_caps("BLUETOOTH LE  V" PL_VERSION, 8, 40, 2, C_PAPER);
    g_fmt(b, sizeof b, "NAME %s", upd_name());
    g_caps(b, 8, 64, 2, C_PAPER);
    g_caps(u->link ? "PHONE CONNECTED" : ((ms / 500u) & 1u) ? "WAITING FOR THE PHONE" : "", 8, 92, 2, C_PAPER);
    if (u->lost) { g_fmt(b, sizeof b, "LOST %d", (int)u->lost); g_caps(b, 8, 164, 2, C_PAPER); }
    if (u->st == UPD_ASK) {
        g_fmt(b, sizeof b, "%d SECTORS TO WRITE", (int)u->want);
        g_caps(b, 8, 124, 2, C_PAPER);
        g_caps("PLAY: INSTALL", 8, 188, 3, C_PAPER);
    }
    g_caps("HOME: BACK TO " UPD_NAME, 8, 220, 2, C_PAPER);
}

static void upd_main(void)
{
    static struct upd_hw hw;
    uint8_t a[6];
    uint32_t last = 0, prev = 0, i, n;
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
    hw.erase = fl_erase4k_ram;
    hw.prog = fl_prog_ram;
    hw.read = fl_read_ram;
    hw.finish = upd_write_ram;
    for (i = 0; i < UPD_AREAS; i++) {
        hw.mem[i] = upd_mem((int)i, &n);
        if (!hw.mem[i]) break;
        hw.len[i] = n;
    }
#if PLAYLOOP_LINK                              /* (no Bluetooth of its own kept: from the flash's ID, the same each time) */
    a[5] = 0;
    if (flash_ok) {
        uint32_t f = irq_save();
        FL_FAR(fl_uid_ram)(flash_uid);
        irq_restore(f);
        for (i = 0; i < 6u; i++) a[i] = (uint8_t)(flash_uid[i] ^ flash_uid[i + 6u] ^ (i < 4u ? flash_uid[i + 12u] : 0u));
        a[5] |= 0xC0u;                         /* a random static address */
    } else {
        a[0] = 0x4E; a[1] = 0x55; a[2] = 0x41; a[3] = 0x47; a[4] = 0x45; a[5] = 0xC1;
    }
    upd_ble_start(&hw, a, 0);                  /* (the SDK board's calibration, as Bluetooth audio's) */
#else
    if (flash_ok) gb_load();                   /* our BR/EDR address: the LE one is made from it, the same each time */
    if (bta.own_set) {
        for (i = 0; i < 6u; i++) a[i] = bta.own[i];
        a[5] |= 0xC0u;                         /* a random static address */
    } else {
        a[0] = 0x4E; a[1] = 0x55; a[2] = 0x41; a[3] = 0x47; a[4] = 0x45; a[5] = 0xC1;
    }
    {
        struct ble_rf_trims t;
        (void)gb_trims(&t);                    /* (our calibration, as Bluetooth audio's) */
        upd_ble_start(&hw, a, &t);
    }
#endif
    fm1_guard_lock_top();
    fm1_irq_enable_all();
    upd_ble_irqs(1);
    for (;;) {
        uint32_t m = fm1_ticks() / (1000u * FM1_TICKS_PER_US), b, down;
        fm1_wdt_feed();
        upd_service();
        fm1_input_scan();
        b = fm1_in.buttons;
        down = b & ~prev;
        prev = b;
        if ((down >> PANEL_BTN[B_HOME]) & 1u) {
            upd_say('q');
            fm1_delay_ms(100);
            fm1_reboot();
        }
        if (((down >> PANEL_BTN[B_PLAY]) & 1u) && upd_get()->st == UPD_ASK) {
            g_clear(C_INK);
            g_caps("INSTALLING", 8, 60, 3, C_PAPER);
            g_caps("DO NOT TURN OFF", 8, 100, 2, C_PAPER);
            g_caps("IT RESTARTS BY ITSELF", 8, 124, 2, C_PAPER);
            g_caps("RED: LINK LOST, OPEN THE PAGE AGAIN", 8, 210, 1, C_PAPER);
            lcd_full = 1;
            lcd_flush();
            fl_app_open = 1;                   /* (the RAM driver may write the app area from now on) */
            upd_stream();                      /* (never comes back: from here only upd_ble.c and RAM code run) */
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
