/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* PlayLoop FM BT (tools/build.py --bta): app.ld with the Bluetooth audio stack's buffers where app.ld leaves SRAM
 * unused, as app_ble.ld places BLE's: .bt_bss behind the RAM code in RAMTEXT (its last 8 KB, kept for RAM-run
 * debugging, unused in a release), .bt_heap behind .noinit in NOINIT (only the boot guard and the crash record use
 * it). Both zeroed by fm1_cstart (_bt_lo .. _bt_hi, _bt2_lo .. _bt2_hi). RAM and POOL as app.ld.
 * app.ld: FELUCCA memory map.
 * Code + constants execute in place from XIP (app.bin offset 0 = 0x02000120).
 * 0x01C00000..0x01C06000 holds .ram_text (code that must run while the flash
 * is busy: the flash driver), then .c1_text in it (the second core's waiting loop, bsp/chip/fm1_cpu1.h: an idle core 1 never
 * fetches from the flash), then .ram_dsp (PlayLoop FM 2.2: the voices, pl_port.h PL_HOT: the audio's hottest loops, out of the
 * reach of the flash cache); 0x01C06000..0x01C08000 stays for RAM-run debug.
 * RAM  : .data/.bss (72 KiB): what the audio and key-scan interrupts touch, small variables
 * POOL : big zero-initialised buffers (FX lines, canvases, the parts' engine memory, the main loop's work
 *        buffers), section .pool. The same SRAM: the RAM / POOL boundary only splits the budget (1.5: 96 / 336
 *        KiB -> 72 / 360 KiB; PlayLoop FM 1.1: 52 / 380 KiB for one kit per pattern); tools/build.py reads
 *        both lengths from here
 * STACKS with 256-byte guard bands; NOINIT survives resets and UBOOT entry.
 * 0x01C7FD50.. is reserved: boot_info, boot-state mailbox, vector table. */
MEMORY
{
    XIP    (rx)  : ORIGIN = 0x02000120, LENGTH = 0x8DFBC
    RAMTEXT (rwx): ORIGIN = 0x01C00000, LENGTH = 0x8000
    RAM    (rwx) : ORIGIN = 0x01C08000, LENGTH = 57K       /* (the update's BLE stack: 5 KB from the pool) */
    POOL   (rw)  : ORIGIN = 0x01C16400, LENGTH = 0x60C00   /* (--bta: 12 KB more, out of the main stack) */
    NOINIT (rw)  : ORIGIN = 0x01C7C000, LENGTH = 0x3D50
}
SECTIONS
{
    /* the entry, then the update's unit (upd_ble.c): an output section of its own, so its strings are not merged
     * with the rest's (it must reach only itself while the rest is written over) */
    .upd_text : { KEEP(*(.text.crt0)) . = ALIGN(4); _upd_lo = .; *upd_ble.o(.text .text.* .rodata .rodata.*) . = ALIGN(4); _upd_hi = .; } > XIP
    .text : { _text_lo = .; *(.text*) *(.rodata*) . = ALIGN(4); _etext = .; } > XIP
    .ram_text : { _rt_start = .; KEEP(*(.ram_text*)) . = ALIGN(4);
                  _c1_start = .; KEEP(*(.c1_text*)) . = ALIGN(4); _c1_end = .;
                  _rd_start = .; KEEP(*(.ram_dsp*)) . = ALIGN(4); _rd_end = .; _rt_end = .; } > RAMTEXT AT > XIP
    _rt_load = LOADADDR(.ram_text);
    .bt_bss (NOLOAD) : { . = ALIGN(8); _bt_lo = .; *(.bt_bss*) . = ALIGN(4); _bt_hi = .; } > RAMTEXT
    .data : { . = ALIGN(4); _data_start = .; *(.data*) *(.sdata*) . = ALIGN(4); _data_end = .; } > RAM AT > XIP
    _data_load = LOADADDR(.data);
    .bss (NOLOAD) : { _bss_start = .; *(.bss*) *(.sbss*) *(COMMON) . = ALIGN(4); _bss_end = .; } > RAM
    .pool (NOLOAD) : { _pool_start = .; *(.pool*) . = ALIGN(4); _pool_end = .; } > POOL
    .noinit (NOLOAD) : { *(.noinit*) } > NOINIT
    .bt_heap (NOLOAD) : { . = ALIGN(8); _bt2_lo = .; *(.bt_heap*) . = ALIGN(4); _bt2_hi = .; } > NOINIT
    _guard0 = 0x01C77000; _ustack_lo = 0x01C77100; _ustack_top = 0x01C7A000;   /* (--bta: 11.75 KB; the main loop's worst is ~3 KB) */
    _guard1 = 0x01C7A000; _sstack_lo = 0x01C7A100; _sstack_top = 0x01C7BC00;   /* (1 KB short of the noinit: with the radio on, the top words of the interrupts' stack came back with a bit set, NUAGE FM-1 tests) */
    /DISCARD/ : { *(.comment) *(.note*) }
}
