/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, TB375FC contributors
 *
 * Tb375fcBtTransportStub.c — inert host transport for the TB375FC Bluetooth driver.
 *
 * package/bluetooth/Tb375fcBluetooth.cpp drives the MT6897 BGFSYS/BEIF H4 ring and
 * hands raw H4 bytes to a host transport. The upstream implementation
 * (UniXNU/QcaBluetooth qbt_transport.c, APSL-2.0 in a GPL-2.0 repository) must not
 * be vendored into this repository, so this stub implements the same contract as a
 * sink, and it remains the fallback transport for kernel links that do not include
 * the clean-room UART.SK archive (build/tb375fc-bt/libTb375fcBt.a, see
 * Tb375fcBtTransportSk.c). Its definitions are therefore weak and hidden, the same
 * dedup pattern the vdec archive uses: with the Sk archive force-loaded the strong
 * Sk definitions win, and without it these weak definitions still satisfy the
 * driver's references. Behaviour is unchanged either way unless the tb375fc-bt-sk
 * boot argument enables the Sk channel:
 *
 *   - qbt_transport_init() succeeds so the worker still powers BGFSYS up and runs
 *     the HCI self-test (WMT Func ON, HCI_Reset, Read_Local_Version, Read_BD_ADDR);
 *   - qbt_transport_active() stays 0 and tx_pending() stays 0, so no host bytes are
 *     injected into the controller;
 *   - qbt_transport_receive() accepts and discards controller bytes so the worker's
 *     drain loop neither spins nor blocks.
 *
 * Result: with tb375fc-bt=1 the kernel side of Bluetooth is exercised and logged,
 * but no Apple userland stack is attached. The clean-room UART.SK transport that
 * can attach one is Tb375fcBtTransportSk.c (see docs/port-bt-cleanroom.md); this
 * file stays in the link as the fallback and as the inert default until that
 * transport is enabled with tb375fc-bt-sk=1.
 */

/* Weak hidden definitions: see the header comment. Every symbol here is also
 * defined (strongly) by Tb375fcBtTransportSk.c in libTb375fcBt.a. */

#include "qbt_transport.h"

extern void kprintf(const char *fmt, ...);

/* Counters shown by the driver's periodic stat line: [0] host bytes accepted from
 * the controller (discarded here), [1] init calls, [2] last boot error, [3] unused. */
__attribute__((weak, visibility("hidden")))
uint32_t qbt_transport_activity[4];

static const struct qbt_transport_ops *g_ops;
static uint32_t g_dropped_bytes;

__attribute__((weak, visibility("hidden")))
int qbt_transport_init(const struct qbt_transport_ops *ops)
{
    g_ops = ops;
    g_dropped_bytes = 0U;
    qbt_transport_activity[1]++;
    kprintf("[tb375fc-bt] host transport stub active: no UART.SK channel, HCI self-test only\n");
    return 0;
}

__attribute__((weak, visibility("hidden")))
void qbt_transport_boot_result(int error, const char *firmware_label, uint32_t baud)
{
    (void)firmware_label;
    (void)baud;
    qbt_transport_activity[2] = (uint32_t)error;
    kprintf("[tb375fc-bt] host transport stub: boot result %d (not forwarded)\n", error);
}

__attribute__((weak, visibility("hidden")))
void qbt_transport_power_result(bool on, int error, const char *firmware_label, uint32_t baud)
{
    (void)firmware_label;
    (void)baud;
    kprintf("[tb375fc-bt] host transport stub: power %s result %d (not forwarded)\n",
            on ? "on" : "off", error);
}

__attribute__((weak, visibility("hidden")))
int qbt_transport_active(void)
{
    (void)g_ops;
    return 0;
}

__attribute__((weak, visibility("hidden")))
uint32_t qbt_transport_tx_pending(void)
{
    return 0U;
}

__attribute__((weak, visibility("hidden")))
uint32_t qbt_transport_tx_take(uint8_t *buffer, uint32_t length)
{
    (void)buffer;
    (void)length;
    return 0U;
}

__attribute__((weak, visibility("hidden")))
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
