/*
  TB375FC Stage 0 - time base, watchdog and the fastboot reset.

  Time: the arch timer (13 MHz on MT6897).  No MMU, no interrupts - just
  CNTPCT_EL0 against CNTFRQ_EL0.

  Watchdog: LK leaves the TOPRGU enabled (MODE 0x2200007d, roughly 30 s) and
  the menu may stay on screen longer than that, so Stage 0 pets it while it
  waits.  Only RESTART is written: overwriting MODE with 0x81 (which clears
  EXRST_EN) makes an expiry hang in the BootROM instead of resetting
  (docs/prior-art-bootmenu-tb375fc.md, otti83's wdt note).  MODE is read, never
  written.

  SPDX-License-Identifier: BSD-2-Clause-Patent
*/

#include "stage0.h"
#include "stage0_io.h"

#define TOPRGU_BASE          0x1C00A000ull
#define TOPRGU_MODE          0x00u
#define TOPRGU_RESTART       0x08u
#define TOPRGU_REBOOT_MODE   0x24u

#define TOPRGU_RESTART_KEY   0x1971u
#define TOPRGU_MODE_BOOTLOADER 3u

/* PSCI 1.0, SMC32: SYSTEM_RESET. */
#define PSCI_SYSTEM_RESET    0x84000009ull

#define MT6897_ARCH_TIMER_HZ 13000000ull

uint64_t stage0_time_ms(void)
{
  uint64_t now;
  uint64_t freq;

  __asm__ volatile("isb" : : : "memory");
  __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now));
  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
  if (freq == 0) {
    freq = MT6897_ARCH_TIMER_HZ;
  }
  /* Split the division so that now * 1000 cannot overflow. */
  return (now / freq) * 1000ull + ((now % freq) * 1000ull) / freq;
}

void stage0_wdt_pet(void)
{
  mmio_write32(TOPRGU_BASE + TOPRGU_RESTART, TOPRGU_RESTART_KEY);
}

uint32_t stage0_wdt_mode(void)
{
  return mmio_read32(TOPRGU_BASE + TOPRGU_MODE);
}

/*
  "FASTBOOT" menu entry: ask LK for its bootloader mode and reset.

  reboot-mode at TOPRGU + 0x24 survives the reset it causes and LK interprets
  its low nibble (2 recovery, 3 bootloader, 6 ddr-reserve).  That is measured
  on MT6897 by iPocOS; on this unit it still has to be confirmed.  If the SMC
  returns, the caller falls back to Android.
*/
void stage0_reboot_fastboot(void)
{
  uint32_t mode = mmio_read32(TOPRGU_BASE + TOPRGU_REBOOT_MODE);

  mmio_write32(TOPRGU_BASE + TOPRGU_REBOOT_MODE,
               (mode & ~0xFu) | TOPRGU_MODE_BOOTLOADER);
  __asm__ volatile("dsb sy" : : : "memory");

  {
    register uint64_t x0 __asm__("x0") = PSCI_SYSTEM_RESET;
    __asm__ volatile("smc #0" : "+r"(x0) : : "x1", "x2", "x3", "memory");
  }

  /* PSCI refused; the caller chains Android. */
}
