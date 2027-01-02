/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, TB375FC contributors
 *
 * Tb375fcBtTransportSk.c — clean-room UART.SK host transport for the TB375FC
 * Bluetooth driver (docs/port-bt-cleanroom.md path B, P1).
 *
 * package/bluetooth/Tb375fcBluetooth.cpp drives the MT6897 BGFSYS/BEIF H4 ring
 * and hands raw H4 bytes to the transport contract declared in qbt_transport.h
 * (that header is our own declaration, written from the MIT driver's call
 * sites; this file implements the same contract that
 * Tb375fcBtTransportStub.c implements as an inert sink).
 *
 * What this file adds is the host-facing channel:
 *   - a kern_control registered under the interop name
 *     "com.apple.uart.sk.bluetooth" (PF_SYSTEM / SYSPROTO_CONTROL socket),
 *   - three read-only sysctls kern.qbt_boot / kern.qbt_power_on /
 *     kern.qbt_firmware for host tools such as BlueTool,
 *   - an H4 frame parser on the controller->host side with a bounded replay
 *     buffer, so a client that attaches after the driver's power-on self-test
 *     still receives the controller event bytes seen so far,
 *   - a host->controller byte queue the worker drains into its H4 shim.
 *
 * Provenance / clean-room boundary (docs/port-bt-cleanroom.md §5): no byte,
 * comment, structure layout or naming from UniXNU/QcaBluetooth (GPL-2.0 /
 * APSL-2.0) or otti83 (GPL-2.0-only / APSL-2.0) is used here. The interop
 * facts this implementation relies on are only:
 *   - kctl name "com.apple.uart.sk.bluetooth", H4 encoding, sysctl names
 *     kern.qbt_{boot,power_on,firmware} (read-only) — upstream
 *     components.toml runtime_identifiers / sheng device record;
 *   - channel spec {1024, 63, 63}: only the first number has a defensible
 *     kern_ctl_reg mapping (the struct has exactly two buffer sizes), so 1024
 *     is used for both socket buffer sizes and the position of the two 63
 *     values stays an explicit device-test item;
 *   - H4 packet type bytes / length field layouts are Bluetooth Core Spec
 *     facts, cross-checked against the same-package MIT driver's framer;
 *   - "connecting wakes a stopped controller", "queues are cleared on close",
 *     privileged/root-only access — sheng device record behaviour notes.
 * The kern_control / sysctl KPIs used here are the Apple XNU headers this
 * kernel is built from (we are a kernel derivative, not a redistributable
 * kext).
 *
 * Behaviour gating: everything above is inert unless the boot-arg
 * tb375fc-bt-sk (alias bt-sk) is non-zero at the time the driver's worker
 * calls qbt_transport_init(). With the gate off this file behaves exactly like
 * the stub: self-test only, no kctl, no sysctl, controller bytes accepted and
 * discarded, tx stays empty. The driver only starts the worker when
 * tb375fc-bt / bt is non-zero, so with both boot-args absent nothing in this
 * file runs, allocates or registers anything.
 *
 * Link-time role: this object is force-loaded from build/tb375fc-bt/
 * libTb375fcBt.a with strong definitions of the qbt_transport symbols, while
 * Tb375fcBtTransportStub.c (libTb375fcWireless.a) keeps weak hidden
 * definitions of the same names (the same dedup pattern the vdec archive
 * uses). Removing the bt archive from the link falls back to the stub without
 * any other change.
 */

#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <sys/sysctl.h>
#include <sys/errno.h>
#include <kern/locks.h>
#include <pexpert/pexpert.h>
#include <string.h>

#include "qbt_transport.h"

/* =========================================================================
 * Interop facts and derived constants
 * ========================================================================= */

/* Fact: kctl contract name (components.toml runtime_identifiers). */
#define TB375FC_BT_SK_KCTL_NAME "com.apple.uart.sk.bluetooth"
/* Fact: channel spec {1024, 63, 63}; kern_ctl_reg has ctl_sendsize and
 * ctl_recvsize only, so the first number is applied to both and the mapping
 * of the two 63 entries stays a device-test item (docs R2). */
#define TB375FC_BT_SK_SOCK_BUF 1024U
/* Driver call site: the worker copies H4 chunks through 2048-byte buffers
 * (bt_worker rx_buf/tx_buf), so no single frame larger than that is expected
 * on this BEIF ring. */
#define TB375FC_BT_SK_FRAME_MAX 2048U
#define TB375FC_BT_SK_TX_RING (4U * TB375FC_BT_SK_FRAME_MAX)
#define TB375FC_BT_SK_REPLAY (8U * TB375FC_BT_SK_FRAME_MAX)
/* Bounded stack bounce used to copy replay bytes out from under the spin
 * lock; small on purpose (kernel stacks are tight). */
#define TB375FC_BT_SK_BOUNCE 512U
/* Same boot-arg aliasing rule as the driver: tb375fc-bt-sk is preferred,
 * bt-sk stays accepted. */
#define TB375FC_BT_SK_FW_LABEL_MAX 64U

/* =========================================================================
 * State (all static, no allocations except the two lock objects)
 * ========================================================================= */

uint32_t qbt_transport_activity[4];
/* [0] controller bytes accepted by the host transport
 * [1] qbt_transport_init calls
 * [2] last boot result error
 * [3] drops: tx bytes when the host queue is full, events when the client
 *     receive buffer is full */

static const struct qbt_transport_ops *sk_ops;
static lck_grp_t *sk_lck_grp;
static lck_spin_t *sk_lock;
static bool sk_enabled;      /* tb375fc-bt-sk boot-arg gate */
static bool sk_registered;   /* kctl (and sysctls) registered */
static kern_ctl_ref sk_ctlref;
static u_int32_t sk_unit;
static bool sk_client;       /* one host client at a time */

/* Host -> controller byte queue, drained by the driver worker. */
static uint8_t sk_tx[TB375FC_BT_SK_TX_RING];
static uint32_t sk_tx_head, sk_tx_count;

/* Controller -> host: H4 parser state plus bounded replay history. */
static uint8_t sk_h4[TB375FC_BT_SK_FRAME_MAX];
static uint32_t sk_h4_len;
static uint8_t sk_rp[TB375FC_BT_SK_REPLAY];
static uint32_t sk_rp_head, sk_rp_count;

/* sysctl backing store (written from the worker, read from sysctl). */
static int sk_boot_error;
static int sk_power_on;
static char sk_fw_label[TB375FC_BT_SK_FW_LABEL_MAX] = "unknown";

static bool sk_locked_mode(void)
{
    return sk_enabled && sk_lock != NULL;
}

/* =========================================================================
 * H4 framing (Bluetooth Core Spec packet type bytes; the length table mirrors
 * the same-package MIT driver's bt_h4_expected_len so both sides of the
 * bridge agree on frame boundaries)
 * ========================================================================= */

static uint32_t sk_h4_expected(const uint8_t *b, uint32_t have)
{
    if (have == 0U) {
        return 0U;
    }
    switch (b[0]) {
    case 0x01u: /* HCI command: op(2) plen(1) */
        return (have >= 4U) ? (4U + (uint32_t)b[3]) : 0U;
    case 0x02u: /* ACL data: handle/flags(2) dlen(2 LE) */
        return (have >= 5U) ? (5U + (uint32_t)b[3] + ((uint32_t)b[4] << 8)) : 0U;
    case 0x03u: /* SCO data: handle/flags(2) dlen(1) */
        return (have >= 4U) ? (4U + (uint32_t)b[3]) : 0U;
    case 0x04u: /* HCI event: code(1) plen(1) */
        return (have >= 3U) ? (3U + (uint32_t)b[2]) : 0U;
    case 0x05u: /* ISO data (BT Core 5.2): handle(2) dlen(2, PF bit masked) */
        return (have >= 5U) ? (5U + ((uint32_t)b[3] | (((uint32_t)b[4] & 0x3Fu) << 8))) : 0U;
    default:
        /* Unknown type byte: pass through as a one-byte frame so the parser
         * resynchronises on the next type byte (driver framer convention). */
        return 1U;
    }
}

/* Append bytes to the replay history (oldest bytes are overwritten once the
 * bound is reached). Caller holds sk_lock. */
static void sk_replay_append(const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0U; i < n; ++i) {
        sk_rp[sk_rp_head] = p[i];
        sk_rp_head = (sk_rp_head + 1U) % TB375FC_BT_SK_REPLAY;
        if (sk_rp_count < TB375FC_BT_SK_REPLAY) {
            ++sk_rp_count;
        }
    }
}

/* Push one host chunk into the tx queue. Caller holds sk_lock. */
static void sk_tx_append(const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0U; i < n; ++i) {
        if (sk_tx_count >= TB375FC_BT_SK_TX_RING) {
            qbt_transport_activity[3] += (n - i);
            return;
        }
        sk_tx[sk_tx_head] = p[i];
        sk_tx_head = (sk_tx_head + 1U) % TB375FC_BT_SK_TX_RING;
        ++sk_tx_count;
    }
}

/* Send the replay history (or its newest tail) to the attached client. Called
 * from the connect callback with no lock held; ctl_enqueuedata is allowed
 * there. Bytes are copied out in small bounces so the spin lock is never held
 * across a sleeping copyout. */
static void sk_replay_deliver(void)
{
    if (!sk_registered || sk_ctlref == NULL) {
        return;
    }
    uint32_t sent = 0U;
    while (sent < sk_rp_count) {
        size_t space = 0U;
        if (ctl_getenqueuespace(sk_ctlref, sk_unit, &space) != 0 || space == 0U) {
            return;
        }
        uint8_t bounce[TB375FC_BT_SK_BOUNCE];
        uint32_t chunk;
        lck_spin_lock(sk_lock);
        if (sk_rp_count == 0U) {
            lck_spin_unlock(sk_lock);
            return;
        }
        chunk = sk_rp_count - sent;
        if (chunk > sizeof(bounce)) {
            chunk = (uint32_t)sizeof(bounce);
        }
        if ((uint32_t)space < chunk) {
            chunk = (uint32_t)space;
        }
        for (uint32_t i = 0U; i < chunk; ++i) {
            uint32_t idx = (sk_rp_head + TB375FC_BT_SK_REPLAY - sk_rp_count + sent + i) %
                           TB375FC_BT_SK_REPLAY;
            bounce[i] = sk_rp[idx];
        }
        lck_spin_unlock(sk_lock);
        if (ctl_enqueuedata(sk_ctlref, sk_unit, bounce, chunk, 0U) != 0) {
            /* Client buffer full or closing: stop replaying, keep counting. */
            qbt_transport_activity[3] += (sk_rp_count - sent);
            return;
        }
        sent += chunk;
    }
}

/* =========================================================================
 * kern_control callbacks (socket layer context)
 * ========================================================================= */

static errno_t sk_ctl_connect(void *kctlref, struct sockaddr_ctl *sac, void **unitinfo)
{
    (void)kctlref;
    (void)unitinfo;
    if (!sk_registered) {
        return ENODEV;
    }
    lck_spin_lock(sk_lock);
    if (sk_client) {
        lck_spin_unlock(sk_lock);
        return EBUSY; /* one host client (bluetoothd / root tool) at a time */
    }
    sk_client = true;
    sk_unit = sac->sc_unit;
    sk_h4_len = 0U; /* parser restarts per connection */
    lck_spin_unlock(sk_lock);

    /* Fact: attaching to UART.SK also wakes a stopped controller. */
    if (sk_ops != NULL) {
        if (sk_ops->request_power != NULL) {
            (void)sk_ops->request_power(sk_ops->reserved, true);
        }
        if (sk_ops->wake != NULL) {
            sk_ops->wake(sk_ops->reserved);
        }
    }
    kprintf("[tb375fc-bt] UART.SK client attached (kctl id=%u unit=%u); replaying %u B of controller history\n",
            sac->sc_id, sac->sc_unit, sk_rp_count);
    sk_replay_deliver();
    return 0;
}

static errno_t sk_ctl_disconnect(void *kctlref, u_int32_t unit, void *unitinfo)
{
    (void)kctlref;
    (void)unitinfo;
    lck_spin_lock(sk_lock);
    sk_client = false;
    sk_unit = 0U;
    sk_h4_len = 0U;
    /* Fact: on close the UART.SK queues are cleared so stale host bytes are
     * never replayed into the controller after a reconnect. */
    sk_tx_head = 0U;
    sk_tx_count = 0U;
    lck_spin_unlock(sk_lock);
    if (sk_ops != NULL && sk_ops->wake != NULL) {
        sk_ops->wake(sk_ops->reserved); /* worker observes the active->0 edge */
    }
    kprintf("[tb375fc-bt] UART.SK client detached (unit=%u)\n", unit);
    return 0;
}

static errno_t sk_ctl_send(void *kctlref, u_int32_t unit, void *unitinfo, mbuf_t m, int flags)
{
    (void)kctlref;
    (void)unit;
    (void)unitinfo;
    (void)flags;
    if (m == NULL) {
        return 0;
    }
    lck_spin_lock(sk_lock);
    for (mbuf_t cur = m; cur != NULL; cur = mbuf_next(cur)) {
        const uint8_t *data = (const uint8_t *)mbuf_data(cur);
        size_t len = mbuf_len(cur);
        if (data != NULL && len > 0U) {
            sk_tx_append(data, (uint32_t)len);
        }
    }
    lck_spin_unlock(sk_lock);
    mbuf_freem(m); /* the chain belongs to this callback */
    if (sk_ops != NULL && sk_ops->wake != NULL) {
        sk_ops->wake(sk_ops->reserved); /* worker drains the tx queue promptly */
    }
    return 0;
}

static struct kern_ctl_reg sk_ctl_reg = {
    .ctl_name = TB375FC_BT_SK_KCTL_NAME,
    .ctl_id = 0U,          /* dynamically assigned (no CTL_FLAG_REG_ID_UNIT) */
    .ctl_unit = 0U,
    .ctl_flags = CTL_FLAG_PRIVILEGED | CTL_FLAG_REG_SOCK_STREAM,
    .ctl_sendsize = TB375FC_BT_SK_SOCK_BUF,
    .ctl_recvsize = TB375FC_BT_SK_SOCK_BUF,
    .ctl_connect = sk_ctl_connect,
    .ctl_disconnect = sk_ctl_disconnect,
    .ctl_send = sk_ctl_send,
    .ctl_setopt = NULL,    /* socket-layer defaults, tcp_ccdbg convention */
    .ctl_getopt = NULL,
};

/* =========================================================================
 * Read-only sysctls: kern.qbt_boot / kern.qbt_power_on / kern.qbt_firmware
 * (names are interop facts; registered manually because they only exist while
 * the transport is enabled)
 * ========================================================================= */

static int sk_sysctl_fw_string SYSCTL_HANDLER_ARGS
{
    (void)oidp;
    (void)arg1;
    (void)arg2;
    char local[TB375FC_BT_SK_FW_LABEL_MAX];
    lck_spin_lock(sk_lock);
    memcpy(local, sk_fw_label, sizeof(local));
    lck_spin_unlock(sk_lock);
    return SYSCTL_OUT(req, local, strnlen(local, sizeof(local)) + 1U);
}

SYSCTL_OID_MANUAL(_kern, OID_AUTO, qbt_boot,
    CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, &sk_boot_error, 0,
    sysctl_handle_int, "I",
    "TB375FC Bluetooth boot result: 0 = BGFSYS/BEIF/WMT/HCI self-test passed, else the negative error");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, qbt_power_on,
    CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, &sk_power_on, 0,
    sysctl_handle_int, "I",
    "TB375FC Bluetooth controller power state: 1 = powered, 0 = off");
SYSCTL_OID_MANUAL(_kern, OID_AUTO, qbt_firmware,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, sk_fw_label, 0,
    sk_sysctl_fw_string, "A",
    "TB375FC Bluetooth firmware label reported by the BEIF bridge");

/* =========================================================================
 * qbt_transport contract (strong; the stub keeps weak hidden fallbacks)
 * ========================================================================= */

int qbt_transport_init(const struct qbt_transport_ops *ops)
{
    uint32_t arg = 0U;
    bool requested;

    sk_ops = ops;
    qbt_transport_activity[1]++;

    requested = PE_parse_boot_argn("tb375fc-bt-sk", &arg, sizeof(arg)) ||
                PE_parse_boot_argn("bt-sk", &arg, sizeof(arg));
    sk_enabled = requested && arg != 0U;
    if (!sk_enabled) {
        kprintf("[tb375fc-bt] transport sk: compiled in, tb375fc-bt-sk unset -> inert sink (stub behaviour)\n");
        return 0;
    }

    sk_lck_grp = lck_grp_alloc_init("tb375fc.bt.sk", LCK_GRP_ATTR_NULL);
    if (sk_lck_grp == NULL) {
        kprintf("[tb375fc-bt] ERROR: transport sk: lck_grp_alloc_init failed, staying inert\n");
        sk_enabled = false;
        return 0;
    }
    sk_lock = lck_spin_alloc_init(sk_lck_grp, LCK_ATTR_NULL);
    if (sk_lock == NULL) {
        kprintf("[tb375fc-bt] ERROR: transport sk: lck_spin_alloc_init failed, staying inert\n");
        sk_enabled = false;
        return 0;
    }

    errno_t rc = ctl_register(&sk_ctl_reg, &sk_ctlref);
    if (rc != 0) {
        kprintf("[tb375fc-bt] ERROR: transport sk: ctl_register(%s) failed rc=%d, staying inert\n",
                TB375FC_BT_SK_KCTL_NAME, rc);
        sk_ctlref = NULL;
        sk_enabled = false;
        return 0;
    }
    sk_registered = true;

    sysctl_register_oid(&sysctl__kern_qbt_boot);
    sysctl_register_oid(&sysctl__kern_qbt_power_on);
    sysctl_register_oid(&sysctl__kern_qbt_firmware);

    kprintf("[tb375fc-bt] transport sk: kctl \"%s\" registered (id=%u, sock buf %u/%u), sysctls kern.qbt_boot/power_on/firmware live\n",
            TB375FC_BT_SK_KCTL_NAME,
            sk_ctl_reg.ctl_id,
            sk_ctl_reg.ctl_sendsize, sk_ctl_reg.ctl_recvsize);
    return 0;
}

void qbt_transport_boot_result(int error, const char *firmware_label, uint32_t baud)
{
    (void)baud;
    qbt_transport_activity[2] = (uint32_t)error;
    sk_boot_error = error;
    if (firmware_label != NULL && firmware_label[0] != '\0') {
        if (sk_locked_mode()) {
            lck_spin_lock(sk_lock);
            strlcpy(sk_fw_label, firmware_label, sizeof(sk_fw_label));
            lck_spin_unlock(sk_lock);
        } else {
            strlcpy(sk_fw_label, firmware_label, sizeof(sk_fw_label));
        }
    }
    kprintf("[tb375fc-bt] transport sk: boot result %d fw=\"%s\" (sysctl kern.qbt_boot)\n",
            error, sk_fw_label);
}

void qbt_transport_power_result(bool on, int error, const char *firmware_label, uint32_t baud)
{
    (void)baud;
    sk_power_on = on ? 1 : 0;
    if (firmware_label != NULL && firmware_label[0] != '\0') {
        if (sk_locked_mode()) {
            lck_spin_lock(sk_lock);
            strlcpy(sk_fw_label, firmware_label, sizeof(sk_fw_label));
            lck_spin_unlock(sk_lock);
        } else {
            strlcpy(sk_fw_label, firmware_label, sizeof(sk_fw_label));
        }
    }
    if (error != 0) {
        qbt_transport_activity[2] = (uint32_t)error;
        sk_boot_error = error;
    }
    kprintf("[tb375fc-bt] transport sk: power %s result %d (sysctl kern.qbt_power_on=%d)\n",
            on ? "on" : "off", error, sk_power_on);
}

int qbt_transport_active(void)
{
    if (!sk_registered) {
        return 0;
    }
    lck_spin_lock(sk_lock);
    bool attached = sk_client;
    lck_spin_unlock(sk_lock);
    return attached ? 1 : 0;
}

uint32_t qbt_transport_tx_pending(void)
{
    if (!sk_locked_mode()) {
        return 0U;
    }
    lck_spin_lock(sk_lock);
    uint32_t n = sk_tx_count;
    lck_spin_unlock(sk_lock);
    return n;
}

uint32_t qbt_transport_tx_take(uint8_t *buffer, uint32_t length)
{
    if (!sk_locked_mode() || buffer == NULL || length == 0U) {
        return 0U;
    }
    uint32_t taken = 0U;
    lck_spin_lock(sk_lock);
    while (taken < length && sk_tx_count > 0U) {
        uint32_t idx = (sk_tx_head + TB375FC_BT_SK_TX_RING - sk_tx_count) % TB375FC_BT_SK_TX_RING;
        buffer[taken++] = sk_tx[idx];
        --sk_tx_count;
    }
    lck_spin_unlock(sk_lock);
    return taken;
}

uint32_t qbt_transport_receive(const uint8_t *buffer, uint32_t length)
{
    if (buffer == NULL || length == 0U) {
        return 0U;
    }
    if (!sk_locked_mode()) {
        /* Gate off (or registration failed): accept and discard so the
         * worker's drain loop makes progress — the stub contract. */
        qbt_transport_activity[0] += length;
        return length;
    }

    uint32_t off = 0U;
    while (off < length) {
        uint32_t frame_len = 0U;

        lck_spin_lock(sk_lock);
        while (off < length) {
            uint8_t byte = buffer[off++];
            uint32_t want;

            if (sk_h4_len >= sizeof(sk_h4)) {
                /* Oversized/failed frame: resynchronise on the next type
                 * byte instead of growing without bound. */
                sk_h4_len = 0U;
            }
            sk_h4[sk_h4_len++] = byte;
            want = sk_h4_expected(sk_h4, sk_h4_len);
            if (want > sizeof(sk_h4)) {
                sk_h4_len = 0U; /* declared length beyond our frame bound */
                continue;
            }
            if (want > 0U && sk_h4_len >= want) {
                frame_len = want;
                sk_h4_len = 0U;
                break;
            }
        }
        if (frame_len > 0U) {
            sk_replay_append(sk_h4, frame_len);
        }
        const uint8_t *frame = sk_h4; /* sk_h4 still holds the frame bytes */
        bool have_client = sk_client;
        uint32_t unit = sk_unit;
        lck_spin_unlock(sk_lock);

        if (frame_len > 0U && have_client && sk_ctlref != NULL) {
            errno_t erc = ctl_enqueuedata(sk_ctlref, unit, (void *)frame, frame_len, 0U);
            if (erc != 0) {
                /* Client receive buffer full: drop this frame and count it;
                 * the history ring keeps it for the next reconnect. */
                qbt_transport_activity[3]++;
            }
        }
    }

    qbt_transport_activity[0] += length;
    return length;
}
