/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, TB375FC contributors
 *
 * qbt_transport.h — host-side HCI transport contract used by
 * package/bluetooth/Tb375fcBluetooth.cpp.
 *
 * This header is NOT a copy of UniXNU/QcaBluetooth's include/qbt_transport.h and
 * no part of that implementation is vendored here: the QcaBluetooth repository is
 * GPL-2.0 and its qbt_transport.c is APSL-2.0, so it cannot enter this
 * BSD-2-Clause-Patent device repository. The declarations below were written from
 * the call sites of the MIT-licensed TB375FC Bluetooth driver (which only needs
 * the small surface listed here) and are implemented in this package by
 * Tb375fcBtTransportStub.c.
 *
 * Replacing the stub with a clean-room UART.SK (com.apple.uart.sk.bluetooth)
 * kern_control transport is a separate task; keep this contract stable.
 */
#ifndef TB375FC_QBT_TRANSPORT_H
#define TB375FC_QBT_TRANSPORT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Callbacks published by the controller driver. The first member is unused by the
 * MT6897 BEIF bridge (the driver passes nullptr); it is kept so the layout stays
 * pointer-sized and forward compatible. */
struct qbt_transport_ops {
    void *reserved;
    void (*wake)(void *context);
    int  (*request_power)(void *context, bool enabled);
};

/* Registers the callbacks and opens the host channel. 0 = success. */
int qbt_transport_init(const struct qbt_transport_ops *ops);

/* Result notifications for the host stack (boot / power transitions). */
void qbt_transport_boot_result(int error, const char *firmware_label, uint32_t baud);
void qbt_transport_power_result(bool on, int error, const char *firmware_label, uint32_t baud);

/* Non-zero while a host channel (bluetoothd) is attached. */
int qbt_transport_active(void);

/* Host -> controller byte queue. */
uint32_t qbt_transport_tx_pending(void);
uint32_t qbt_transport_tx_take(uint8_t *buffer, uint32_t length);

/* Controller -> host byte sink; returns the number of bytes accepted. */
uint32_t qbt_transport_receive(const uint8_t *buffer, uint32_t length);

/* Diagnostic counters shown by the driver's periodic stat line. */
extern uint32_t qbt_transport_activity[4];

#ifdef __cplusplus
}
#endif

#endif /* TB375FC_QBT_TRANSPORT_H */
