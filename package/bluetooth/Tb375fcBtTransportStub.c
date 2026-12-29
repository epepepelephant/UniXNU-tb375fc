/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, TB375FC contributors
 *
 * Tb375fcBtTransportStub.c — inert host transport for the TB375FC Bluetooth driver.
 *
 * package/bluetooth/Tb375fcBluetooth.cpp drives the MT6897 BGFSYS/BEIF H4 ring and
 * hands raw H4 bytes to a host transport. The upstream implementation
 * (UniXNU/QcaBluetooth qbt_transport.c, APSL-2.0 in a GPL-2.0 repository) must not
 * be vendored into this repository, and no clean-room UART.SK kern_control
 * transport exists yet, so this stub implements the same contract as a sink:
 *
 *   - qbt_transport_init() succeeds so the worker still powers BGFSYS up and runs
 *     the HCI self-test (WMT Func ON, HCI_Reset, Read_Local_Version, Read_BD_ADDR);
 *   - qbt_transport_active() stays 0 and tx_pending() stays 0, so no host bytes are
 *     injected into the controller;
 *   - qbt_transport_receive() accepts and discards controller bytes so the worker's
 *     drain loop neither spins nor blocks.
 *
 * Result: with tb375fc-bt=1 the kernel side of Bluetooth is exercised and logged,
 * but no Apple userland stack is attached. Replacing this file with a real
 * transport is the documented follow-up (see docs/port-wifi-bt.md).
 */

#include "qbt_transport.h"

extern void kprintf(const char *fmt, ...);

/* Counters shown by the driver's periodic stat line: [0] host bytes accepted from
 * the controller (discarded here), [1] init calls, [2] last boot error, [3] unused. */
uint32_t qbt_transport_activity[4];

static const struct qbt_transport_ops *g_ops;
static uint32_t g_dropped_bytes;

int qbt_transport_init(const struct qbt_transport_ops *ops)
{
    g_ops = ops;
    g_dropped_bytes = 0U;
    qbt_transport_activity[1]++;
    kprintf("[tb375fc-bt] host transport stub active: no UART.SK channel, HCI self-test only\n");
    return 0;
}

void qbt_transport_boot_result(int error, const char *firmware_label, uint32_t baud)
{
    (void)firmware_label;
    (void)baud;
    qbt_transport_activity[2] = (uint32_t)error;
    kprintf("[tb375fc-bt] host transport stub: boot result %d (not forwarded)\n", error);
}

void qbt_transport_power_result(bool on, int error, const char *firmware_label, uint32_t baud)
{
    (void)firmware_label;
    (void)baud;
    kprintf("[tb375fc-bt] host transport stub: power %s result %d (not forwarded)\n",
            on ? "on" : "off", error);
}

int qbt_transport_active(void)
{
    (void)g_ops;
    return 0;
}

uint32_t qbt_transport_tx_pending(void)
{
    return 0U;
}

uint32_t qbt_transport_tx_take(uint8_t *buffer, uint32_t length)
{
    (void)buffer;
    (void)length;
    return 0U;
}

uint32_t qbt_transport_receive(const uint8_t *buffer, uint32_t length)
{
    (void)buffer;
    if (length == 0U) {
        return 0U;
    }
    g_dropped_bytes += length;
    qbt_transport_activity[0] = g_dropped_bytes;
    /* Accept everything so the driver's drain loop makes progress; the bytes are
     * discarded because no host channel exists. */
    return length;
}
