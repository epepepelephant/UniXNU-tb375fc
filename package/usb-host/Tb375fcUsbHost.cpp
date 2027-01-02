// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, TB375FC contributors
//
// TB375FC (MT6897) USB-C host / OTG bring-up driver for macOS 27.3.
//
// Independent implementation for this repository. Register addresses, bit masks and
// the bring-up order are hardware facts taken from the TB375FC device tree and the
// MT6897 / MT6375 register documentation; no code, comment or script was copied from
// any unlicensed source (see NOTICE.additions.md).
//
// SAFETY
//   The tablet has ONE USB-C port. usb-host=1 takes the single mtu3/xHCI controller
//   out of USB device mode, which disconnects the USB CDC serial console, and turns on
//   the MT6375 5 V OTG boost. Only enable it while physically beside the tablet (hold
//   Volume-Down + Power to get back to fastboot). Everything is off by default.
//
// Boot-args (all default off):
//   usb-host=0        inert; nothing is mapped, no register is touched (default)
//   usb-host=2        read-only probe: IPPC identification and xHCI capability/port dump
//   usb-host=1        full bring-up: OTG VBUS, USB2 PHY host mode, mtu3 IPPC host
//                     switch, xHCI reset and a periodic root-hub port report
//   usb-host-vbus=1   required in addition to usb-host=1 when package/macos-power is
//                     running (no nopower=1): that driver polls the MT6375 over the
//                     same I2C5 bus and does not take this driver's bus lock, so the
//                     VBUS boost writes are refused unless this flag is given
//   usb-host-poll-s=N seconds between root-hub reports in mode 1 (default 5)
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/startup.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
void kprintf(const char *fmt, ...);
void delay(int usec);
}

namespace {

/* ---- Physical addresses (TB375FC device tree) ---- */
constexpr uint64_t kXhci0        = 0x11200000ULL; /* xhci0, 4 KiB, GIC SPI 0xa1 */
constexpr uint64_t kMtu3Ippc     = 0x11203E00ULL; /* mtu3 IPPC block inside the 0x11203000 page */
constexpr uint64_t kXsphyU2      = 0x11E40000ULL; /* usb2-phy0 */
constexpr uint64_t kI2c5         = 0x11F01000ULL; /* i2c5 -> MT6375 PMU at 0x34 */
constexpr uint64_t kMapSize      = 0x1000ULL;

/* ---- mtu3 IPPC (host/device power and port control) ---- */
constexpr uint32_t kIppcPwCtrl1   = 0x0004U;
constexpr uint32_t kIppcPwCtrl2   = 0x0008U;
constexpr uint32_t kIppcPwSts1    = 0x0010U;
constexpr uint32_t kIppcPwSts2    = 0x0014U;
constexpr uint32_t kIppcXhciCap   = 0x0024U;
constexpr uint32_t kIppcU3Ctrl0   = 0x0030U; /* + 4 * port */
constexpr uint32_t kIppcU2Ctrl0   = 0x0050U; /* + 4 * port */
constexpr uint32_t kIppcHwId      = 0x00A0U;

constexpr uint32_t kBitHostPdn    = 1U << 0;
constexpr uint32_t kBitDevPdn     = 1U << 0;
constexpr uint32_t kStsSysPll     = 1U << 0;
constexpr uint32_t kStsRefRst     = 1U << 8;
constexpr uint32_t kStsSys125Rst  = 1U << 10;
constexpr uint32_t kStsXhciRst    = 1U << 11;

constexpr uint32_t kU3PortHostSel = 1U << 2;
constexpr uint32_t kU3PortPdn     = 1U << 1;
constexpr uint32_t kU3PortDis     = 1U << 0;

constexpr uint32_t kU2PortIddig     = 1U << 12;
constexpr uint32_t kU2PortForceIddig = 1U << 11;
constexpr uint32_t kU2PortVbusValid = 1U << 9;
constexpr uint32_t kU2PortHost      = 1U << 2;
constexpr uint32_t kU2PortPdn       = 1U << 1;
constexpr uint32_t kU2PortDis       = 1U << 0;

/* ---- xsphy USB2 PHY ---- */
constexpr uint32_t kPhyAcr0     = 0x0300U;
constexpr uint32_t kPhyAcr4     = 0x0320U;
constexpr uint32_t kPhyAcr6     = 0x0318U;
constexpr uint32_t kPhyDtm0     = 0x0368U;
constexpr uint32_t kPhyDtm1     = 0x036CU;

constexpr uint32_t kAcr0IntrEn      = 1U << 5;
constexpr uint32_t kAcr4GpioCtlMask = (1U << 9) | (1U << 8);
constexpr uint32_t kAcr6Bc11SwEn    = 1U << 23;

constexpr uint32_t kDtm0ForceUart   = 1U << 26;
constexpr uint32_t kDtm0ForceSuspm  = 1U << 18;
constexpr uint32_t kDtm0Suspm       = 1U << 3;
constexpr uint32_t kDtm1UartEn      = 1U << 16;
constexpr uint32_t kDtm1ForceIddig  = 1U << 9;
constexpr uint32_t kDtm1VbusValid   = 1U << 5;
constexpr uint32_t kDtm1SessEnd     = 1U << 4;
constexpr uint32_t kDtm1AValid      = 1U << 2;
constexpr uint32_t kDtm1Iddig       = 1U << 1;

/* ---- MT6897 I2C v2 (polling) ---- */
constexpr uint32_t kI2cDataPort     = 0x00U;
constexpr uint32_t kI2cIntrMask     = 0x08U;
constexpr uint32_t kI2cIntrStat     = 0x0CU;
constexpr uint32_t kI2cControl      = 0x10U;
constexpr uint32_t kI2cTransferLen  = 0x14U;
constexpr uint32_t kI2cTransacLen   = 0x18U;
constexpr uint32_t kI2cStart        = 0x24U;
constexpr uint32_t kI2cFifoClr      = 0x38U;
constexpr uint32_t kI2cTransferAux  = 0x44U;
constexpr uint32_t kI2cSlaveAddr1   = 0x94U;

constexpr uint16_t kI2cIntrAll      = 0x01FFU;
constexpr uint16_t kI2cIntrDone     = 0x0001U;
constexpr uint16_t kI2cIntrError    = 0x000EU;
constexpr uint16_t kI2cCtrlRs       = 1U << 1;
constexpr uint16_t kI2cCtrlClkExt   = 1U << 3;
constexpr uint16_t kI2cCtrlDirChange = 1U << 4;
constexpr uint16_t kI2cCtrlAckErr   = 1U << 5;

/* ---- MT6375 PMU (7-bit slave 0x34 on i2c5) ---- */
constexpr uint8_t kMt6375Slave      = 0x34U;
constexpr uint8_t kRegDevInfo       = 0x00U;
constexpr uint8_t kRegPasCode1      = 0x07U;  /* 0x69 opens the hidden registers, 0x00 closes them */
constexpr uint8_t kRegChgTop1       = 0x20U;  /* bit0 CHG_EN, bit2 OTG_EN */
constexpr uint8_t kRegChgTop2       = 0x21U;  /* bits 7:6 clock frequency */
constexpr uint8_t kRegChgVsys       = 0x29U;  /* bit7 bleed disable */
constexpr uint8_t kRegOtgVoltage    = 0x31U;  /* bits 5:0, 4.85 V + (sel - 20) * 25 mV */
constexpr uint8_t kRegOtgCurrent    = 0x32U;  /* bits 2:0, 0 = 0.5 A .. 3 = 1.3 A */
constexpr uint8_t kRegChgDumy0      = 0x35U;  /* bits 1:0 clamp */
constexpr uint8_t kRegChgHdBuck5    = 0x40U;  /* bits 7:6 ramp */
constexpr uint8_t kOtgEnBit         = 0x04U;
constexpr uint8_t kVidMask          = 0xF0U;
constexpr uint8_t kVidExpected      = 0x70U;

/* ---- xHCI 1.1 ---- */
constexpr uint32_t kXhciCapLenVer   = 0x00U;
constexpr uint32_t kXhciHcParams1   = 0x04U;
constexpr uint32_t kXhciHcParams2   = 0x08U;
constexpr uint32_t kXhciHccParams1  = 0x10U;
constexpr uint32_t kXhciOpUsbCmd    = 0x00U;
constexpr uint32_t kXhciOpUsbSts    = 0x04U;
constexpr uint32_t kXhciOpPortSc    = 0x400U; /* + 0x10 * port */
constexpr uint32_t kUsbCmdRun       = 1U << 0;
constexpr uint32_t kUsbCmdHcRst     = 1U << 1;
constexpr uint32_t kUsbStsHch       = 1U << 0;
constexpr uint32_t kUsbStsCnr       = 1U << 11;

struct Region {
    vm_offset_t base = 0;
    bool valid() const { return base != 0; }
};

inline uint32_t rd32(vm_offset_t base, uint32_t off)
{
    const uint32_t value = *reinterpret_cast<volatile uint32_t *>(base + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return value;
}

inline void wr32(vm_offset_t base, uint32_t off, uint32_t value)
{
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(base + off) = value;
    __asm__ volatile("dsb st" ::: "memory");
}

inline void rmw32(vm_offset_t base, uint32_t off, uint32_t mask, uint32_t value)
{
    wr32(base, off, (rd32(base, off) & ~mask) | (value & mask));
}

inline uint16_t rd16(vm_offset_t base, uint32_t off)
{
    const uint16_t value = *reinterpret_cast<volatile uint16_t *>(base + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return value;
}

inline void wr16(vm_offset_t base, uint32_t off, uint16_t value)
{
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint16_t *>(base + off) = value;
    __asm__ volatile("dsb st" ::: "memory");
}

inline uint8_t rd8(vm_offset_t base, uint32_t off)
{
    const uint8_t value = *reinterpret_cast<volatile uint8_t *>(base + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return value;
}

inline void wr8(vm_offset_t base, uint32_t off, uint8_t value)
{
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint8_t *>(base + off) = value;
    __asm__ volatile("dsb st" ::: "memory");
}

Region mapRegion(uint64_t phys)
{
    Region region;
    region.base = ml_io_map(phys, kMapSize);
    return region;
}

/* ---- MT6375 over i2c5 ---- */
int i2c5Settle(vm_offset_t bus)
{
    for (int spin = 0; spin < 2000; ++spin) {
        const uint16_t status = rd16(bus, kI2cIntrStat);
        if (status & (kI2cIntrDone | kI2cIntrError)) {
            wr16(bus, kI2cIntrStat, kI2cIntrAll);
            return (status & kI2cIntrError) ? -1 : 0;
        }
        delay(10);
    }
    wr16(bus, kI2cIntrStat, kI2cIntrAll);
    return -2;
}

void i2c5Prepare(vm_offset_t bus, uint16_t control)
{
    wr16(bus, kI2cIntrMask, 0);
    wr16(bus, kI2cIntrStat, kI2cIntrAll);
    wr16(bus, kI2cFifoClr, 0x0001);
    wr16(bus, kI2cControl, control);
    wr16(bus, kI2cSlaveAddr1, static_cast<uint16_t>(kMt6375Slave << 1));
}

int mt6375Read(vm_offset_t bus, uint8_t reg, uint8_t *out)
{
    if (!bus || !out) return -3;
    i2c5Prepare(bus, kI2cCtrlAckErr | kI2cCtrlClkExt | kI2cCtrlDirChange | kI2cCtrlRs);
    wr16(bus, kI2cTransferLen, 1);
    wr16(bus, kI2cTransferAux, 1);
    wr16(bus, kI2cTransacLen, 2);
    wr8(bus, kI2cDataPort, reg);
    wr16(bus, kI2cStart, 0x0001);
    const int rc = i2c5Settle(bus);
    if (rc != 0) return rc;
    *out = rd8(bus, kI2cDataPort);
    return 0;
}

int mt6375Write(vm_offset_t bus, uint8_t reg, uint8_t value)
{
    if (!bus) return -3;
    i2c5Prepare(bus, kI2cCtrlAckErr | kI2cCtrlClkExt);
    wr16(bus, kI2cTransferLen, 2);
    wr16(bus, kI2cTransacLen, 1);
    wr8(bus, kI2cDataPort, reg);
    wr8(bus, kI2cDataPort, value);
    wr16(bus, kI2cStart, 0x0001);
    return i2c5Settle(bus);
}

int mt6375Update(vm_offset_t bus, uint8_t reg, uint8_t mask, uint8_t value)
{
    uint8_t current = 0;
    const int rc = mt6375Read(bus, reg, &current);
    if (rc != 0) return rc;
    return mt6375Write(bus, reg, static_cast<uint8_t>((current & ~mask) | (value & mask)));
}

/* 5.00 V / 1.3 A OTG boost on the MT6375 (enable = true) or back to the charger defaults. */
int setOtgVbus(vm_offset_t bus, bool enable)
{
    uint8_t dev = 0;
    if (mt6375Read(bus, kRegDevInfo, &dev) != 0 || (dev & kVidMask) != kVidExpected) {
        kprintf("[tb375fc-usbhost] mt6375 not identified (dev=0x%02x)\n", dev);
        return -2;
    }
    if (enable) {
        /* Stop buck charging first so the boost does not fight CHG_EN. */
        (void)mt6375Update(bus, kRegChgTop1, 0x01U, 0x00U);
        /* Boost compensation sequence through the hidden registers. */
        (void)mt6375Write(bus, kRegPasCode1, 0x69U);
        (void)mt6375Update(bus, kRegChgTop2, 0xC0U, 0x00U);
        (void)mt6375Update(bus, kRegChgDumy0, 0x03U, 0x03U);
        (void)mt6375Update(bus, kRegChgHdBuck5, 0xC0U, 0xC0U);
        (void)mt6375Update(bus, kRegChgVsys, 0x80U, 0x00U);
        (void)mt6375Write(bus, kRegPasCode1, 0x00U);
        /* sel 26 -> 4.85 V + 6 * 25 mV = 5.00 V; current sel 3 -> 1.3 A. */
        (void)mt6375Update(bus, kRegOtgVoltage, 0x3FU, 26U);
        (void)mt6375Update(bus, kRegOtgCurrent, 0x07U, 3U);
        (void)mt6375Update(bus, kRegChgTop1, kOtgEnBit, kOtgEnBit);
        delay(20000);
    } else {
        (void)mt6375Update(bus, kRegChgTop1, kOtgEnBit, 0x00U);
        (void)mt6375Write(bus, kRegPasCode1, 0x69U);
        (void)mt6375Update(bus, kRegChgTop2, 0xC0U, 0x40U);
        (void)mt6375Update(bus, kRegChgDumy0, 0x03U, 0x00U);
        (void)mt6375Update(bus, kRegChgHdBuck5, 0xC0U, 0x40U);
        (void)mt6375Update(bus, kRegChgVsys, 0x80U, 0x80U);
        (void)mt6375Write(bus, kRegPasCode1, 0x00U);
    }
    uint8_t top1 = 0, otgv = 0, otgc = 0;
    (void)mt6375Read(bus, kRegChgTop1, &top1);
    (void)mt6375Read(bus, kRegOtgVoltage, &otgv);
    (void)mt6375Read(bus, kRegOtgCurrent, &otgc);
    kprintf("[tb375fc-usbhost] mt6375 otg=%u top1=0x%02x v=0x%02x c=0x%02x\n",
            enable ? 1U : 0U, top1, otgv, otgc);
    return 0;
}

/* Force the USB2 PHY into A-device (host) role: IDDIG = 0, VBUSVALID/AVALID = 1. */
void phyForceHost(vm_offset_t phy)
{
    rmw32(phy, kPhyAcr6, kAcr6Bc11SwEn, 0U);
    rmw32(phy, kPhyAcr0, kAcr0IntrEn, kAcr0IntrEn);
    rmw32(phy, kPhyAcr4, kAcr4GpioCtlMask, 0U);

    rmw32(phy, kPhyDtm0, kDtm0ForceUart | kDtm0ForceSuspm | kDtm0Suspm, 0U);

    const uint32_t dtm1 = (rd32(phy, kPhyDtm1) & ~(kDtm1UartEn | kDtm1Iddig | kDtm1SessEnd)) |
                          (kDtm1ForceIddig | kDtm1VbusValid | kDtm1AValid);
    wr32(phy, kPhyDtm1, dtm1);
    delay(1000);
    kprintf("[tb375fc-usbhost] xsphy host: acr6=0x%08x dtm0=0x%08x dtm1=0x%08x\n",
            rd32(phy, kPhyAcr6), rd32(phy, kPhyDtm0), rd32(phy, kPhyDtm1));
}

/* Power down the device IP, power up the host IP and route every port to the host. */
int ippcSwitchToHost(vm_offset_t ippc)
{
    const uint32_t cap = rd32(ippc, kIppcXhciCap);
    const uint32_t u2ports = (cap >> 8) & 0xFFU;
    const uint32_t u3ports = cap & 0xFFU;
    kprintf("[tb375fc-usbhost] ippc hw_id=0x%08x xhci_cap=0x%08x (u2=%u u3=%u)\n",
            rd32(ippc, kIppcHwId), cap, u2ports, u3ports);

    rmw32(ippc, kIppcPwCtrl2, kBitDevPdn, kBitDevPdn);
    rmw32(ippc, kIppcPwCtrl1, kBitHostPdn, 0U);

    for (uint32_t port = 0; port < u3ports && port < 4U; ++port) {
        rmw32(ippc, kIppcU3Ctrl0 + port * 4U,
              kU3PortPdn | kU3PortDis | kU3PortHostSel,
              kU3PortHostSel);
    }
    for (uint32_t port = 0; port < u2ports && port < 4U; ++port) {
        rmw32(ippc, kIppcU2Ctrl0 + port * 4U,
              kU2PortPdn | kU2PortDis | kU2PortIddig |
              kU2PortVbusValid | kU2PortHost | kU2PortForceIddig,
              kU2PortVbusValid | kU2PortHost | kU2PortForceIddig);
    }

    const uint32_t want = kStsSysPll | kStsRefRst | kStsSys125Rst | kStsXhciRst;
    uint32_t sts1 = 0;
    for (int spin = 0; spin < 200; ++spin) {
        sts1 = rd32(ippc, kIppcPwSts1);
        if ((sts1 & want) == want) {
            kprintf("[tb375fc-usbhost] ippc clocks stable: sts1=0x%08x sts2=0x%08x\n",
                    sts1, rd32(ippc, kIppcPwSts2));
            return 0;
        }
        delay(500);
    }
    kprintf("[tb375fc-usbhost] ippc clock wait timeout: sts1=0x%08x want=0x%08x\n", sts1, want);
    return -1;
}

void xhciReport(vm_offset_t xhci, bool reset)
{
    const uint32_t capver = rd32(xhci, kXhciCapLenVer);
    const uint8_t caplen = static_cast<uint8_t>(capver & 0xFFU);
    const uint16_t version = static_cast<uint16_t>((capver >> 16) & 0xFFFFU);
    const uint32_t hcs1 = rd32(xhci, kXhciHcParams1);
    const uint32_t slots = hcs1 & 0xFFU;
    const uint32_t ports = (hcs1 >> 24) & 0xFFU;

    kprintf("[tb375fc-usbhost] xhci0 caplen=0x%x ver=0x%04x slots=%u ports=%u hcs2=0x%08x hcc1=0x%08x\n",
            caplen, version, slots, ports, rd32(xhci, kXhciHcParams2), rd32(xhci, kXhciHccParams1));
    if (caplen < 0x20U || caplen > 0x100U) {
        kprintf("[tb375fc-usbhost] xhci0 unexpected caplen=0x%x (controller powered down?)\n", caplen);
        return;
    }

    const uint32_t cmd = rd32(xhci, caplen + kXhciOpUsbCmd);
    if (reset) {
        wr32(xhci, caplen + kXhciOpUsbCmd, cmd & ~kUsbCmdRun);
        for (int spin = 0; spin < 100 && !(rd32(xhci, caplen + kXhciOpUsbSts) & kUsbStsHch); ++spin) {
            delay(500);
        }
        wr32(xhci, caplen + kXhciOpUsbCmd, kUsbCmdHcRst);
        for (int spin = 0; spin < 200; ++spin) {
            if (!(rd32(xhci, caplen + kXhciOpUsbCmd) & kUsbCmdHcRst) &&
                !(rd32(xhci, caplen + kXhciOpUsbSts) & kUsbStsCnr)) {
                break;
            }
            delay(1000);
        }
        kprintf("[tb375fc-usbhost] xhci0 after HCRST: usbcmd=0x%08x usbsts=0x%08x\n",
                rd32(xhci, caplen + kXhciOpUsbCmd), rd32(xhci, caplen + kXhciOpUsbSts));
    } else {
        kprintf("[tb375fc-usbhost] xhci0 op: usbcmd=0x%08x usbsts=0x%08x\n",
                cmd, rd32(xhci, caplen + kXhciOpUsbSts));
    }

    for (uint32_t port = 0; port < ports && port < 8U; ++port) {
        const uint32_t portsc = rd32(xhci, caplen + kXhciOpPortSc + port * 0x10U);
        kprintf("[tb375fc-usbhost] xhci0 port%u: portsc=0x%08x ccs=%u ped=%u pp=%u speed=%u pls=%u\n",
                port + 1U, portsc, portsc & 1U, (portsc >> 1) & 1U, (portsc >> 9) & 1U,
                (portsc >> 10) & 0xFU, (portsc >> 5) & 0xFU);
    }
}

uint32_t gMode = 0;
uint32_t gPollSeconds = 5;

void __attribute__((noreturn)) usbHostThread(void *param __unused, wait_result_t wr __unused)
{
    /* Let early boot finish so the console and the PMIC settle. */
    delay_for_interval(6, NSEC_PER_SEC);

    const Region ippcPage = mapRegion(kMtu3Ippc & ~0xFFFULL);
    const Region xhci = mapRegion(kXhci0);
    if (!ippcPage.valid() || !xhci.valid()) {
        kprintf("[tb375fc-usbhost] ml_io_map failed (ippc=%p xhci=%p)\n",
                (void *)ippcPage.base, (void *)xhci.base);
        for (;;) delay_for_interval(3600, NSEC_PER_SEC);
    }
    const vm_offset_t ippc = ippcPage.base + (kMtu3Ippc & 0xFFFU);

    if (gMode == 2U) {
        /* Read-only: no VBUS, no PHY write, no mode switch; USB CDC stays up. */
        kprintf("[tb375fc-usbhost] mode 2 (read-only): hw_id=0x%08x pw1=0x%08x pw2=0x%08x sts1=0x%08x cap=0x%08x\n",
                rd32(ippc, kIppcHwId), rd32(ippc, kIppcPwCtrl1), rd32(ippc, kIppcPwCtrl2),
                rd32(ippc, kIppcPwSts1), rd32(ippc, kIppcXhciCap));
        xhciReport(xhci.base, false);
        for (;;) delay_for_interval(3600, NSEC_PER_SEC);
    }

    /* Mode 1: the USB CDC console dies here. */
    kprintf("[tb375fc-usbhost] mode 1: bringing up USB-C host (VBUS + PHY + IPPC + xHCI)\n");

    uint32_t nopower = 0;
    const bool powerDriverActive = !(PE_parse_boot_argn("nopower", &nopower, sizeof(nopower)) && nopower != 0U);
    uint32_t vbusOverride = 0;
    const bool vbusAllowed = !powerDriverActive ||
                             (PE_parse_boot_argn("usb-host-vbus", &vbusOverride, sizeof(vbusOverride)) && vbusOverride != 0U);
    if (!vbusAllowed) {
        kprintf("[tb375fc-usbhost] VBUS boost skipped: package/macos-power owns i2c5 (add nopower=1 or usb-host-vbus=1)\n");
    } else {
        const Region bus = mapRegion(kI2c5);
        if (!bus.valid()) {
            kprintf("[tb375fc-usbhost] ml_io_map(i2c5) failed\n");
        } else {
            (void)setOtgVbus(bus.base, true);
        }
    }

    const Region phy = mapRegion(kXsphyU2);
    if (phy.valid()) {
        phyForceHost(phy.base);
    } else {
        kprintf("[tb375fc-usbhost] ml_io_map(usb2 phy) failed\n");
    }

    if (ippcSwitchToHost(ippc) != 0) {
        kprintf("[tb375fc-usbhost] host switch failed; leaving the controller alone\n");
        for (;;) delay_for_interval(3600, NSEC_PER_SEC);
    }
    delay_for_interval(500, NSEC_PER_MSEC);
    xhciReport(xhci.base, true);

    for (;;) {
        delay_for_interval(gPollSeconds, NSEC_PER_SEC);
        xhciReport(xhci.base, false);
    }
}

void usbHostInit(void)
{
    uint32_t mode = 0;
    if (!PE_parse_boot_argn("usb-host", &mode, sizeof(mode)) || mode == 0U) {
        /* Default: inert, so the USB CDC console is never disturbed. */
        return;
    }
    if (mode > 2U) {
        kprintf("[tb375fc-usbhost] ignoring usb-host=%u (valid: 0, 1, 2)\n", mode);
        return;
    }
    uint32_t poll = 0;
    if (PE_parse_boot_argn("usb-host-poll-s", &poll, sizeof(poll)) && poll >= 1U && poll <= 300U) {
        gPollSeconds = poll;
    }
    gMode = mode;
    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(usbHostThread, nullptr, &thread) == KERN_SUCCESS && thread != THREAD_NULL) {
        thread_deallocate(thread);
        kprintf("[tb375fc-usbhost] scheduled (usb-host=%u, poll=%us)\n", mode, gPollSeconds);
    } else {
        kprintf("[tb375fc-usbhost] ERROR: kernel_thread_start failed\n");
    }
}

}  // namespace

STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, usbHostInit);
