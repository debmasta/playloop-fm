/* SPDX-License-Identifier: GPL-3.0-only */
/* The update from a phone over Bluetooth LE: the part that keeps running while the firmware is written over
 * (upd_ble.c, a unit of its own the linker puts first in the flash, right after the entry: the sectors it lies in are
 * the last ones written). The rest (the screen, the keys, the start) is the firmware's (fm1_upd.c). */
#ifndef UPD_BLE_H
#define UPD_BLE_H
#include <stdint.h>

#define UPD_MAGIC 0x55504431u                  /* "UPD1": .noinit mark, the next boot is the update's */
#define UPD_LO 0x4000u                         /* the app area: 143 sectors of 4 KiB from here */
#define UPD_SECS 143u
#define UPD_AREAS 10u

struct upd_job { uint32_t off; const uint8_t *src; };
struct upd_hw {                                /* what the firmware gives (all of it RAM: it stays while the flash changes) */
    int (*erase)(uint32_t off, uint32_t *took_us);                 /* its flash driver's RAM functions, the app area */
    int (*prog)(uint32_t off, const uint8_t *src, uint32_t n, uint32_t *took_us);   /* open (FL_RANGE_OK) */
    int (*read)(uint32_t off, uint8_t *dst, uint32_t n);
    void (*finish)(const struct upd_job *job, uint32_t n, uint8_t *chk);   /* RAM: the sectors given, then a reset */
    uint8_t *mem[UPD_AREAS];                   /* free RAM in this boot, the first at least 16 KB (0: no more) */
    uint32_t len[UPD_AREAS];
};
enum { UPD_WAIT, UPD_ASK, UPD_STREAM, UPD_FAIL };
struct upd_info {
    uint8_t st, link, n_staged, n_ok;          /* st: UPD_*; link: a phone connected */
    uint16_t want, done;                       /* ('G') the sectors to come, those written or kept */
    uint32_t bytes, lost, slots, protect;
};

/* the radio and the stack (the BLE interrupts' vectors set, held): addr our LE address (0: a random one), trims the
 * radio's (struct ble_rf_trims; 0: the SDK board's, the rest measured) */
void upd_ble_start(const struct upd_hw *hw, const uint8_t addr[6], const void *trims);
void upd_ble_irqs(int on);
void upd_service(void);                        /* main loop: the frames in */
const struct upd_info *upd_get(void);
const char *upd_name(void);                    /* "NUAGE 1A2B" */
void upd_say(uint8_t c);                       /* a one-byte notice to the page ('q': cancelled on the FM-1) */
void upd_stream(void) __attribute__((noreturn));   /* PLAY at UPD_ASK: from here on only this unit and RAM run */
#endif
