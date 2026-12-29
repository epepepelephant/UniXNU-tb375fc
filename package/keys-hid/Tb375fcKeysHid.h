/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TB375FC macOS 27.3 (26C5035r) key HID ABI shared with the key poller.
 *
 * package/power-m9/Tb375fcKeysPolicy.cpp (branch port/audio-power-usb) already polls the
 * three physical keys (MT6363 TOPSTATUS over PMIF SWINF_2 + MT6897 KPD) and logs edges;
 * it deliberately delivers no events because macOS 27.3 needs an IOHIDDevice whose vtable
 * is adopted at runtime. This header is the hand-off point: the poller keeps the registers
 * and the sampling, this package publishes the HID device and turns a key mask into input
 * reports. Nothing is polled here, so the two never fight over PMIF or KPD.
 *
 * Merge note (see docs/port-gaps.md): the poller adds
 *     extern "C" void tb375fc_keys_hid_report(uint8_t mask) __attribute__((weak_import));
 *     ...
 *     tb375fc_keys_hid_report(sample);   // after the debounced edge is accepted
 * (or includes this header with -I package/keys-hid). The symbols below are the mask the
 * poller already computes internally (kMaskPower / kMaskVolUp / kMaskVolDown).
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bit mask of the pressed keys; 0 = all released. */
#define TB375FC_KEY_POWER    (1u << 0)
#define TB375FC_KEY_VOL_UP   (1u << 1)
#define TB375FC_KEY_VOL_DOWN (1u << 2)

/* Deliver the current key state to the published IOHIDDevice. Safe to call from any
 * context and at any time: it returns immediately until the device is published and
 * ignores a mask equal to the previous one. The caller keeps ownership of the polling
 * loop and of every register access. */
void tb375fc_keys_hid_report(uint8_t mask);

#ifdef __cplusplus
}
#endif
