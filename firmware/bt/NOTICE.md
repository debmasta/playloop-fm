# Bluetooth audio (GR!MM BT)

The Bluetooth stack in this folder is Henri David's own Bluetooth stack from
[Optimist](https://github.com/w0ts/optimist), as [fm1-base](https://github.com/styvesgoupil/fm1-base)
carries it (commit 0246d85): `br/` (BR/EDR and the A2DP source: inquiry, page, Secure Simple Pairing, L2CAP,
AVDTP, AVRCP, SDP, AFH) and the four files of `ble/` the radio's start-up needs. NUAGE adds the rest of `ble/`,
Optimist's BLE stack and its baseband driver (w0ts/optimist d562db7, `firmware/src/ble/`) for the update over
Bluetooth LE (`firmware/playloop/fm1_upd.c`); changed: `ble_att.c` and `ble.h` (BLE_RAW_PIPE, the MIDI I/O
characteristic as a byte pipe), `ble_cfg.h` (the name "NUAGE"). Its files are offered under
`GPL-3.0-only OR MPL-2.0` (w0ts/optimist#55) and are taken here under GPL-3.0-only, as the rest of GR!MM.

The radio's drivers in `firmware/hal/` (`fm1_ble.h`, `fm1_ble_rf.h`, `fm1_bredr.h`, `fm1_rf_cal.h`,
`fm1_rf_regs.h`) are felucca-bsp's (fm1-base's `bsp/chip`, commit 8d46af0), same licence offer.
`ble_rf_tables.h` is felucca-bsp's `ble_rf_tables_v15.h`: JieLi's `rf_init` tables as M-VAVE's stock V15 firmware
runs them (Apache-2.0, see its header).

Third-party parts, under their own licences:
- `br/sbc/`: the SBC encoder of Android's Bluetooth stack (Copyright 1999-2012 Broadcom Corporation, AOSP),
  Apache-2.0 (`LICENSES/Apache-2.0-AOSP-SBC.txt`)
- `br/uECC.c`, `uECC.h`, `uECC_vli.h`, `types.h`, `curve-specific.inc`, `platform-specific.inc`, `asm_*.inc`:
  micro-ecc by Kenneth MacKay, BSD-2-Clause (`LICENSES/BSD-2-Clause-micro-ecc.txt`)

Changed here: `br/bt_acl.c` and `br/bt_safer.c` put a few buffers in the pool (`IN_POOL`), for GR!MM's RAM;
`br/bt_inq.c` gives the LE block a 1.5 KB window (64 B let it write over what followed);
`br/bt_acl.c` starts each stream from a fresh SBC encoder (the agreed channel mode) and an empty packet.
