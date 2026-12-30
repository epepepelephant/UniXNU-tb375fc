// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, TB375FC contributors
/*
 * Tb375fcWifiEthBridge.cpp — en0 <-> ConnSys Wi-Fi data-plane bridge.
 *
 * The Wi-Fi engine (Tb375fcWifiEngine.h) talks to a virtual Ethernet port through
 * the small C contract that liimagination's Tb375fcDummyEth.cpp implements:
 *
 *     tb375fc_eth_register_tx(cb)          engine -> host TX hook
 *     tb375fc_eth_rx_deliver(frame, len)   engine -> host RX
 *     tb375fc_eth_set_link(up, speed)      engine -> link state
 *
 * Our device repository already owns the single en0 IOEthernetController in
 * package/macos-eth/Tb375fcEthernet.cpp, which adopts the prelinked
 * IONetworkingFamily vtable at runtime (no IONetworkingFamily headers or link
 * symbols, so a second controller class cannot be compiled here). Publishing a
 * second controller would also create two en0 candidates, so this file instead
 * implements the same contract on top of the existing controller:
 *
 *   TX: Tb375fcEthernet.cpp's outputPacket override forwards every frame to
 *       tb375fc_wifi_eth_tx() (weak import, absent = current dummy behaviour).
 *   RX: frames are injected into the en0 ifnet with the documented
 *       ifnet_input() KPI, which is what IONetworkInterface::inputPacket ends up
 *       calling when no input filter is installed.
 *   Link: delegated to tb375fc_ethernet_set_link() exported by the controller.
 *
 * Everything is inert until the ConnSys driver is enabled with the
 * tb375fc-connsys / connsys boot-arg (default off) and the engine registers a TX
 * callback, so the default boot keeps today's dummy en0 behaviour.
 */

#include <stdint.h>
#include <string.h>

#include <IOKit/IOLib.h>
#include <net/kpi_interface.h>
#include <sys/kpi_mbuf.h>

/*
 * mbuf type for data packets (XNU bsd/sys/mbuf.h enum value); the wireless
 * archive compiles against osfmk/libkern includes only, so the BSD-side
 * enum is not reachable and we declare the numeric value locally.
 */
#ifndef MT_DATA
#define MT_DATA 1
#endif

extern "C" {

typedef int (*tb375fc_eth_tx_cb_t)(const uint8_t *frame, uint32_t len);

/* Contract consumed by Tb375fcWifiEngine.h. */
void tb375fc_eth_register_tx(tb375fc_eth_tx_cb_t cb);
int  tb375fc_eth_rx_deliver(const uint8_t *frame, uint32_t len);
void tb375fc_eth_set_link(bool up, uint64_t speed_bps);

/* Called by package/macos-eth/Tb375fcEthernet.cpp from its outputPacket override. */
int  tb375fc_wifi_eth_tx(const uint8_t *frame, uint32_t len);

/* Exported by package/macos-eth/Tb375fcEthernet.cpp; weak import so this archive
 * links even when the services archive is not part of the kernel. */
extern void tb375fc_ethernet_set_link(bool up, uint64_t speed_bps) __attribute__((weak_import));

}

namespace {

constexpr uint32_t kMinFrame = 14U;    /* Ethernet II header */
constexpr uint32_t kMaxFrame = 1600U;  /* engine RX/TX buffer limit */

volatile tb375fc_eth_tx_cb_t g_tx_cb = nullptr;
ifnet_t g_en0 = nullptr;
uint32_t g_en0_misses = 0;

ifnet_t resolve_en0()
{
    ifnet_t *list = nullptr;
    u_int32_t count = 0;
    if (ifnet_list_get(IFNET_FAMILY_ETHERNET, &list, &count) != 0 || list == nullptr) {
        return nullptr;
    }
    ifnet_t found = nullptr;
    for (u_int32_t i = 0; i < count && found == nullptr; ++i) {
        ifnet_t candidate = list[i];
        if (candidate == nullptr) {
            continue;
        }
        const char *name = ifnet_name(candidate);
        if (name != nullptr && strcmp(name, "en") == 0 && ifnet_unit(candidate) == 0U) {
            /* Keep our own reference; ifnet_list_free() drops the list's one. */
            if (ifnet_reference(candidate) == 0) {
                found = candidate;
            }
        }
    }
    ifnet_list_free(list);
    return found;
}

ifnet_t en0_ifnet()
{
    if (g_en0 == nullptr) {
        g_en0 = resolve_en0();
        if (g_en0 != nullptr) {
            printf("TB375FC Wi-Fi bridge: RX/TX bound to en0 (ifindex %u)\n", ifnet_index(g_en0));
        }
    }
    return g_en0;
}

} // namespace

extern "C" void tb375fc_eth_register_tx(tb375fc_eth_tx_cb_t cb)
{
    g_tx_cb = cb;
    printf("TB375FC Wi-Fi bridge: TX callback %s\n", cb ? "registered" : "cleared");
}

extern "C" int tb375fc_wifi_eth_tx(const uint8_t *frame, uint32_t len)
{
    const tb375fc_eth_tx_cb_t cb = g_tx_cb;
    if (cb == nullptr || frame == nullptr || len < kMinFrame || len > kMaxFrame) {
        return -1;
    }
    return cb(frame, len);
}

extern "C" int tb375fc_eth_rx_deliver(const uint8_t *frame, uint32_t len)
{
    if (frame == nullptr || len < kMinFrame || len > kMaxFrame) {
        return -1;
    }
    ifnet_t ifp = en0_ifnet();
    if (ifp == nullptr) {
        if (++g_en0_misses <= 4U) {
            printf("TB375FC Wi-Fi bridge: en0 not found, dropping RX frame (%u)\n", g_en0_misses);
        }
        return -2;
    }

    mbuf_t m = nullptr;
    if (mbuf_gethdr(MBUF_DONTWAIT, MT_DATA, &m) != 0 || m == nullptr) {
        return -3;
    }
    if (mbuf_copyback(m, 0, len, frame, MBUF_DONTWAIT) != 0) {
        mbuf_freem(m);
        return -4;
    }
    mbuf_pkthdr_setlen(m, len);

    /* ifnet_input() owns (and on error frees) the mbuf chain. */
    return ifnet_input(ifp, m, nullptr) == 0 ? 0 : -5;
}

extern "C" void tb375fc_eth_set_link(bool up, uint64_t speed_bps)
{
    if (tb375fc_ethernet_set_link) {
        tb375fc_ethernet_set_link(up, speed_bps);
    }
}
