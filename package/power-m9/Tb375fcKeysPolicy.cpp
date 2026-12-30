// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, TB375FC contributors
//
// TB375FC (MT6897) physical key poller and display-blank policy for macOS 27.3.
//
// Written for this repository from the hardware facts in docs/design-display-touch.md
// (MT6363 TOPSTATUS over PMIF SWINF_2, MT6897 KPD) and from the verified register
// constants already used by package/touch-m4/Tb375fcButtonsProbe.cpp (MIT, same repo).
//
// What this driver does and does not do
//   * It reads Power, Volume-Up (MT6363 TOPSTATUS 0x1E, active low, through PMIF
//     0x1CC04000 AP SWINF_2) and Volume-Down (KPD 0x1C00E000 KP_MEM1 bit 0, active low).
//   * It delivers NO key events to macOS. macOS 27.3 needs an IOHIDDevice whose vtable
//     is adopted at runtime (see package/touch-m4/Tb375fcTouchHidMacos.cpp); the
//     existing iPadOS HID path (Tb375fcButtonsHid.cpp) binds the 24A446 ABI and must
//     not be compiled into a 26C5035r kernel. Volume keys therefore only appear in
//     the log until that macOS HID device exists. See docs/port-audio-power-usb.md.
//   * With keys-blank=1 a long Power press blanks the panel through the weak backlight
//     hook and marks the display off (gTb375fcDisplayOff), which is what the audio
//     driver reads to power the four amplifiers down; the next Power press restores it.
//   * It never touches PSCI, CPU_SUSPEND or the sleep domain. The board keeps
//     sleep-disabled=1 in the ADT: there is no Apple PMGR/SEP, PSCI CPU_SUSPEND returns
//     -2 without MCUPM firmware and the CPU resume path is not validated. Screen blank
//     is the only "sleep" this driver implements.
//
// Boot-args (all default off):
//   keys=0            inert (default): nothing is mapped and no register is read
//   keys=1            poll the three keys and log edges
//   keys-log=0/1      log every accepted edge (default 1)
//   keys-poll-ms=N    poll interval, clamped to 5..100 (default 15)
//   keys-hold-ms=N    Power hold time that blanks the panel, 0 disables it (default 0)
//   keys-blank=1      allow the long-press blank/wake path (default 0)
//
// Do not enable this together with buttons=1 (package/touch-m4): both read PMIF
// SWINF_2 and this driver keeps its own lock, so concurrent readers can still observe
// a corrupted MT6363_TOPSTATUS.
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
}

namespace {

/* ---- PMIF (SPMI master) ---- */
constexpr uint64_t kPmifPhys        = 0x1CC04000ULL;
constexpr uint32_t kPmifSwinf2Acc   = 0x0880U;
constexpr uint32_t kPmifSwinf2Data  = 0x0894U;
constexpr uint32_t kPmifSwinf2VldClr = 0x08A4U;
constexpr uint32_t kPmifSwinf2Sta   = 0x08A8U;
constexpr uint32_t kPmifFsmMask     = 0x000EU;
constexpr uint32_t kPmifFsmIdle     = 0x0000U;
constexpr uint32_t kPmifFsmWfVldClr = 0x000CU;
constexpr uint32_t kPmifCmdExtRegLong = 0x3U;

/* ---- MT6363 PMIC (SPMI slave 4) ---- */
constexpr uint8_t  kMt6363Sid       = 4U;
constexpr uint16_t kMt6363TopStatus = 0x001EU;
constexpr uint8_t  kTopPowerBit     = 1U << 1; /* active low */
constexpr uint8_t  kTopVolUpBit     = 1U << 3; /* active low */

/* ---- MT6897 keypad controller ---- */
constexpr uint64_t kKpdPhys         = 0x1C00E000ULL;
constexpr uint32_t kKpdMem1         = 0x0004U;
constexpr uint32_t kKpdMem2         = 0x0008U;
constexpr uint32_t kKpdDebounce     = 0x0018U;
constexpr uint32_t kKpdEn           = 0x0024U;
constexpr uint32_t kKpdVolDownBit   = 1U << 0; /* active low */

constexpr uint8_t  kMaskPower       = 1U << 0;
constexpr uint8_t  kMaskVolUp       = 1U << 1;
constexpr uint8_t  kMaskVolDown     = 1U << 2;

vm_offset_t gPmif = 0;
vm_offset_t gKpd = 0;
uint32_t gLog = 1;
uint32_t gPollMs = 15;
uint32_t gHoldMs = 0;
bool gBlankAllowed = false;
volatile uint32_t gSpmiLock = 0;

/* Providers of other archives, imported weak: scripts/build-tb375fc-pm.py generates
 * hidden weak defaults for these declarations, because an undefined weak symbol fails
 * the arm64e kernel link. gTb375fcDisplayOff comes from package/backlight-m7 or the
 * Tb375fcStubs.c default; tb375fc_backlight_display_power from package/backlight-m7. */
extern "C" volatile uint32_t gTb375fcDisplayOff __attribute__((weak_import));
extern "C" void tb375fc_backlight_display_power(bool on) __attribute__((weak_import));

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

struct SpmiGuard {
    SpmiGuard()
    {
        while (__atomic_exchange_n(&gSpmiLock, 1U, __ATOMIC_ACQUIRE) != 0U) {
            IODelay(1);
        }
    }
    ~SpmiGuard() { __atomic_store_n(&gSpmiLock, 0U, __ATOMIC_RELEASE); }
};

/* One byte from MT6363 through PMIF AP SWINF_2 (read-only EXT_REG_LONG). */
int pmifRead8(uint8_t sid, uint16_t reg, uint8_t *out)
{
    if (!gPmif || !out) return -1;
    SpmiGuard guard;

    if ((rd32(gPmif, kPmifSwinf2Sta) & kPmifFsmMask) == kPmifFsmWfVldClr) {
        wr32(gPmif, kPmifSwinf2VldClr, 1U); /* stale WFVLDCLR left by the bootloader */
    }
    bool idle = false;
    for (uint32_t spin = 0; spin < 2000U; ++spin) {
        if ((rd32(gPmif, kPmifSwinf2Sta) & kPmifFsmMask) == kPmifFsmIdle) {
            idle = true;
            break;
        }
        IODelay(1);
    }
    if (!idle) return -2;

    const uint32_t command = (kPmifCmdExtRegLong << 30) | ((uint32_t)(sid & 0xFU) << 24) | (uint32_t)reg;
    wr32(gPmif, kPmifSwinf2Acc, command);

    bool valid = false;
    for (uint32_t spin = 0; spin < 2000U; ++spin) {
        if ((rd32(gPmif, kPmifSwinf2Sta) & kPmifFsmMask) == kPmifFsmWfVldClr) {
            valid = true;
            break;
        }
        IODelay(1);
    }
    if (!valid) return -3;

    const uint32_t data = rd32(gPmif, kPmifSwinf2Data);
    wr32(gPmif, kPmifSwinf2VldClr, 1U);
    *out = static_cast<uint8_t>(data & 0xFFU);
    return 0;
}

/* Bit mask of the pressed keys (0 = released). A zero TOPSTATUS byte is not a valid
 * reading (bit 4 is always 1 on this PMIC), so it is discarded. */
uint8_t sampleKeys(bool *pmifOk)
{
    uint8_t top = 0xFFU;
    const int rc = pmifRead8(kMt6363Sid, kMt6363TopStatus, &top);
    *pmifOk = (rc == 0);
    uint8_t mask = 0;
    if (rc == 0 && top != 0x00U) {
        if ((top & kTopPowerBit) == 0U) mask |= kMaskPower;
        if ((top & kTopVolUpBit) == 0U) mask |= kMaskVolUp;
    }
    if (gKpd) {
        const uint32_t mem1 = rd32(gKpd, kKpdMem1);
        if ((mem1 & kKpdVolDownBit) == 0U) mask |= kMaskVolDown;
    }
    return mask;
}

void noteDisplayOff(bool off)
{
    if (&gTb375fcDisplayOff != nullptr) {
        __atomic_store_n(&gTb375fcDisplayOff, off ? 1U : 0U, __ATOMIC_RELEASE);
    }
    if (&tb375fc_backlight_display_power != nullptr) {
        tb375fc_backlight_display_power(!off);
    }
}

void __attribute__((noreturn)) keysThread(void *param __unused, wait_result_t wr __unused)
{
    IOSleep(3000); /* let IOKit and the panel settle before the first read */

    if (gKpd) {
        const uint32_t en = rd32(gKpd, kKpdEn);
        if ((en & 1U) == 0U) {
            /* The bootloader left the keypad block disabled; enable it and read back. */
            wr32(gKpd, kKpdEn, en | 1U);
            kprintf("[tb375fc-keys] KPD enabled (was 0x%08x, now 0x%08x)\n", en, rd32(gKpd, kKpdEn));
        }
        kprintf("[tb375fc-keys] KPD mem1=0x%08x mem2=0x%08x debounce=0x%08x\n",
                rd32(gKpd, kKpdMem1), rd32(gKpd, kKpdMem2), rd32(gKpd, kKpdDebounce));
    }

    uint8_t stable = 0;
    uint8_t last = 0;
    uint32_t powerHeldMs = 0;
    bool blanked = false;
    bool armed = true; /* all keys must be released once before an edge counts */
    uint32_t failures = 0;

    for (;;) {
        bool pmifOk = false;
        const uint8_t sample = sampleKeys(&pmifOk);
        if (!pmifOk) {
            if (++failures == 1U || (failures % 64U) == 0U) {
                kprintf("[tb375fc-keys] PMIF read failed (%u times)\n", failures);
            }
        } else {
            failures = 0;
        }

        if (sample == last) {
            if (stable != sample) {
                stable = sample;
                if (sample == 0U) {
                    armed = true;
                } else if (armed) {
                    armed = false;
                    if (gLog) {
                        kprintf("[tb375fc-keys] pressed: power=%u volup=%u voldown=%u\n",
                                (sample & kMaskPower) ? 1U : 0U,
                                (sample & kMaskVolUp) ? 1U : 0U,
                                (sample & kMaskVolDown) ? 1U : 0U);
                    }
                    if (blanked && (sample & kMaskPower) && gBlankAllowed) {
                        kprintf("[tb375fc-keys] power press while blanked -> display on\n");
                        noteDisplayOff(false);
                        blanked = false;
                    }
                }
                if (gLog && stable == 0U) {
                    kprintf("[tb375fc-keys] released\n");
                }
            }
        }
        last = sample;

        if (gHoldMs != 0U && gBlankAllowed && (sample & kMaskPower) && !blanked) {
            powerHeldMs += gPollMs;
            if (powerHeldMs >= gHoldMs) {
                kprintf("[tb375fc-keys] power held %ums -> display blank\n", powerHeldMs);
                noteDisplayOff(true);
                blanked = true;
                powerHeldMs = 0;
            }
        } else {
            powerHeldMs = 0;
        }

        IOSleep(gPollMs);
    }
}

void keysInit(void)
{
    uint32_t enabled = 0;
    if (!PE_parse_boot_argn("keys", &enabled, sizeof(enabled)) || enabled == 0U) {
        return; /* default off: no mapping, no register access */
    }
    (void)PE_parse_boot_argn("keys-log", &gLog, sizeof(gLog));
    uint32_t poll = 0;
    if (PE_parse_boot_argn("keys-poll-ms", &poll, sizeof(poll)) && poll >= 5U && poll <= 100U) {
        gPollMs = poll;
    }
    uint32_t hold = 0;
    if (PE_parse_boot_argn("keys-hold-ms", &hold, sizeof(hold)) && hold >= 500U && hold <= 10000U) {
        gHoldMs = hold;
    }
    uint32_t blank = 0;
    gBlankAllowed = PE_parse_boot_argn("keys-blank", &blank, sizeof(blank)) && blank != 0U;

    gPmif = ml_io_map(kPmifPhys, 0x1000);
    gKpd = ml_io_map(kKpdPhys, 0x1000);
    if (!gPmif) {
        kprintf("[tb375fc-keys] ml_io_map(PMIF) failed; driver inert\n");
        return;
    }

    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(keysThread, nullptr, &thread) == KERN_SUCCESS && thread != THREAD_NULL) {
        thread_deallocate(thread);
        kprintf("[tb375fc-keys] started (poll=%ums hold=%ums blank=%u); no HID device is published on macOS 27.3\n",
                gPollMs, gHoldMs, gBlankAllowed ? 1U : 0U);
    } else {
        kprintf("[tb375fc-keys] ERROR: kernel_thread_start failed\n");
    }
}

}  // namespace

STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, keysInit);
