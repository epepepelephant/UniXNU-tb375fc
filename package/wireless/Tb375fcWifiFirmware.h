/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, TB375FC contributors
 *
 * Tb375fcWifiFirmware.h — placeholder manifest for the MT6897 ConnSys (soc7_0)
 * Wi-Fi firmware. Zero vendor bytes live in this repository: this header only
 * records which files the port expects, where they must be staged at runtime and
 * how they are injected after the build.
 *
 * Not compiled into the kernel archive. The driver in this package starts the
 * firmware that the boot chain (LK) already preloaded into the read-only ConnSys
 * EMI window (INIT_CMD_ID_FW_IMAGE_START 0x42 with u4Address = 0), so no firmware
 * image is embedded in the kernel. The files below are only needed for
 *   1. verification of the preloaded copy (tb375fc-connsys-ctl probe / emi-dump),
 *   2. the deterministic "load from a checked file" fallback
 *      (tb375fc-connsys-ctl emi-load-rom writes soc7_0_ram_wmmcu_1_1_hdr.bin back
 *      into the EMI window before wifi-up), and
 *   3. userland staging so the same files can be hashed against
 *      proprietary-files.txt.
 *
 * Post-build injection (never committed):
 *   - Extract from the user's own device (root) or from the stock connsys_wifi_a
 *     partition (UFS LUN2, GPT entry sdc42) with tb375fc-connsys-ctl ufs-read, or
 *     from the unencrypted stock update package for reference only.
 *   - Copy into the macOS volume at TB375FC_WIFI_FW_DIR (below) with mode 0600,
 *     owner root:wheel, e.g.
 *         install -m 0600 -o root -g wheel WIFI_RAM_CODE_soc7_0_1_1.bin \
 *                 /usr/local/firmware/mt6897/
 *   - Record size + SHA-256 in proprietary-files.txt; keep the binaries in the
 *     local .cache/firmware directory only.
 *   - The kernel does not read these paths itself; nothing in the boot payload,
 *     boot_a image or kernel archive is patched with vendor bytes.
 *
 * The NVRAM/calibration area (ConnSys EMI +0x3AE234) contains the factory MAC and
 * calibration data. It must never be printed, committed or logged.
 */
#ifndef TB375FC_WIFI_FIRMWARE_H
#define TB375FC_WIFI_FIRMWARE_H

#include <stdint.h>

/* Runtime staging directory on the macOS volume (root-owned, 0700). */
#define TB375FC_WIFI_FW_DIR "/usr/local/firmware/mt6897"

/* Placeholder marker: proves the slot table is present without carrying bytes. */
#define TB375FC_WIFI_FW_SLOT_MAGIC "TB375FC_WIFI_FW_SLOT_V1"

struct Tb375fcFirmwareSlot {
    const char *name;         /* file name under TB375FC_WIFI_FW_DIR */
    const char *device_source;/* where it comes from on the stock device */
    uint32_t    max_bytes;    /* staging upper bound, not the real file size */
    const char *consumer;     /* which path uses it */
};

static const struct Tb375fcFirmwareSlot kTb375fcWifiFirmwareSlots[] = {
    { "WIFI_RAM_CODE_soc7_0_1_1.bin",
      "/vendor/firmware or connsys_wifi_a (sdc42)",
      2u * 1024u * 1024u,
      "Wi-Fi RAM code; deterministic FWDL fallback / preloaded-copy verification" },
    { "soc7_0_ram_wmmcu_1_1_hdr.bin",
      "/vendor/firmware or connsys_wifi_a (sdc42)",
      1u * 1024u * 1024u,
      "WMMCU header; tb375fc-connsys-ctl emi-load-rom writes it to the EMI window" },
    { "wifi.cfg",
      "/vendor/firmware",
      64u * 1024u,
      "configuration reference only (not consumed by the kernel driver)" },
    { "conninfra.cfg",
      "/vendor/firmware",
      64u * 1024u,
      "configuration reference only (not consumed by the kernel driver)" },
    { "txpowerctrl.cfg",
      "/vendor/firmware",
      64u * 1024u,
      "configuration reference only (not consumed by the kernel driver)" },
};

#define TB375FC_WIFI_FW_SLOT_COUNT \
    (sizeof(kTb375fcWifiFirmwareSlots) / sizeof(kTb375fcWifiFirmwareSlots[0]))

#endif /* TB375FC_WIFI_FIRMWARE_H */
