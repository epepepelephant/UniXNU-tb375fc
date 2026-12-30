/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, TB375FC contributors
 *
 * Tb375fcBtFirmware.h — placeholder manifest for the MT6897 ConnSys (BGFSYS /
 * MT6637) Bluetooth firmware. Zero vendor bytes live in this repository.
 *
 * Not compiled into the kernel archive. package/bluetooth/Tb375fcBluetooth.cpp
 * expects the boot chain (LK) to have preloaded the BT MCU and BT RAM firmware
 * into the read-only ConnSys EMI window (0x8CC00000, size 0x2E0000) before the
 * kernel starts; the driver only powers BGFSYS up, initialises the CONNLOG /
 * coredump / BEIF rings and runs the HCI self-test. The files below are needed
 * for verification of that preloaded copy and for a future deterministic
 * firmware-download fallback.
 *
 * Post-build injection (never committed):
 *   - Extract from the user's own device (root) or from the stock connsys_bt_a
 *     partition (UFS LUN2, GPT entry sdc41) with tb375fc-connsys-ctl ufs-read, or
 *     from the unencrypted stock update package for reference only.
 *   - Copy into the macOS volume at TB375FC_BT_FW_DIR with mode 0600,
 *     owner root:wheel.
 *   - Record size + SHA-256 in proprietary-files.txt; keep the binaries in the
 *     local .cache/firmware directory only.
 *   - The kernel does not read these paths itself; nothing in the boot payload,
 *     boot_a image or kernel archive is patched with vendor bytes.
 *
 * The BEIF ring (ConnSys EMI +0xBA0000) carries live HCI traffic; the CONNLOG and
 * coredump windows (+0xB48000 / +0xB58000) must not be dumped into logs that leave
 * the device.
 */
#ifndef TB375FC_BT_FIRMWARE_H
#define TB375FC_BT_FIRMWARE_H

#include <stdint.h>

/* Runtime staging directory on the macOS volume (root-owned, 0700). */
#define TB375FC_BT_FW_DIR "/usr/local/firmware/mt6897"

/* Placeholder marker: proves the slot table is present without carrying bytes. */
#define TB375FC_BT_FW_SLOT_MAGIC "TB375FC_BT_FW_SLOT_V1"

struct Tb375fcBtFirmwareSlot {
    const char *name;          /* file name under TB375FC_BT_FW_DIR */
    const char *device_source; /* where it comes from on the stock device */
    uint32_t    max_bytes;     /* staging upper bound, not the real file size */
    const char *consumer;      /* which path uses it */
};

static const struct Tb375fcBtFirmwareSlot kTb375fcBtFirmwareSlots[] = {
    { "soc7_0_ram_mcu_1_1_hdr.bin",
      "/vendor/firmware or connsys_bt_a (sdc41)",
      1u * 1024u * 1024u,
      "BT MCU ROM patch header; preloaded-copy verification" },
    { "soc7_0_ram_bt_1_1_hdr.bin",
      "/vendor/firmware or connsys_bt_a (sdc41)",
      1u * 1024u * 1024u,
      "BT RAM firmware header; preloaded-copy verification" },
    { "BT_FW.cfg",
      "/vendor/firmware",
      64u * 1024u,
      "configuration reference only (not consumed by the kernel driver)" },
};

#define TB375FC_BT_FW_SLOT_COUNT \
    (sizeof(kTb375fcBtFirmwareSlots) / sizeof(kTb375fcBtFirmwareSlots[0]))

#endif /* TB375FC_BT_FIRMWARE_H */
