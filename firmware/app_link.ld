/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* PlayLoop FM's Link build (tools/build.py --link): app.ld's map with the RAM / POOL boundary moved up 12 KB for the
 * radio (firmware/radio: its state and the Wi-Fi's DMA buffers, which must sit below 0x01C20000, in .bss); the pool gives
 * them up. The tape and the echo are as long as in the normal build (2.6.0), so little is left: tools/build.py asks for
 * 4 KB free in each here.
 * The rest as app.ld:
 * FELUCCA memory map.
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
    RAM    (rwx) : ORIGIN = 0x01C08000, LENGTH = 0x10100
    POOL   (rw)  : ORIGIN = 0x01C18100, LENGTH = 0x5BF00
    NOINIT (rw)  : ORIGIN = 0x01C7C000, LENGTH = 0x3D50
}
SECTIONS
{
    /* the entry, then the update's unit (upd_ble.c, the phone's update as in the --bta build), first in the flash and
     * an output section of its own; its variables behind the RAM code (.bt_bss), in no-one's way */
    .upd_text : { KEEP(*(.text.crt0)) . = ALIGN(4); _upd_lo = .; *upd_ble.o(.text .text.* .rodata .rodata.*) . = ALIGN(4); _upd_hi = .; } > XIP
    .text : { _text_lo = .; *(.text*) *(.rodata*) . = ALIGN(4); _etext = .; } > XIP
    .ram_text : { _rt_start = .; KEEP(*(.ram_text*)) . = ALIGN(4);
                  _c1_start = .; KEEP(*(.c1_text*)) . = ALIGN(4); _c1_end = .;
                  _rd_start = .; KEEP(*(.ram_dsp*)) . = ALIGN(4); _rd_end = .; _rt_end = .; } > RAMTEXT AT > XIP
    _rt_load = LOADADDR(.ram_text);
    .bt_bss (NOLOAD) : { . = ALIGN(8); _bt_lo = .; *upd_ble.o(.bss .bss.* .sbss* .bt_bss* COMMON) . = ALIGN(4); _bt_hi = .; _bt2_lo = .; _bt2_hi = .; } > RAMTEXT
    .data : { . = ALIGN(4); _data_start = .; *(.data*) *(.sdata*) . = ALIGN(4); _data_end = .; } > RAM AT > XIP
    _data_load = LOADADDR(.data);
    .bss (NOLOAD) : { _bss_start = .; *(.bss*) *(.sbss*) *(COMMON) . = ALIGN(4); _bss_end = .; } > RAM
    .pool (NOLOAD) : { _pool_start = .; *(.pool*) . = ALIGN(4); _pool_end = .; } > POOL
    .noinit (NOLOAD) : { *(.noinit*) } > NOINIT
    _guard0 = 0x01C74000; _ustack_lo = 0x01C74100; _ustack_top = 0x01C7A000;
    _guard1 = 0x01C7A000; _sstack_lo = 0x01C7A100; _sstack_top = 0x01C7C000;
    /DISCARD/ : { *(.comment) *(.note*) }
}
