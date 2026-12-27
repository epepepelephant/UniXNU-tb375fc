#ifndef _PLATFORM_REGISTERS_H_
#define _PLATFORM_REGISTERS_H_

//
// WatchDog Timer Values (TOPRGU at 0x1C00A000)
//
// WDT_MODE_KEY disables the watchdog (MODE=0x22000000). Our PlatformSec.c
// intentionally does NOT write it: LK's armed watchdog (MODE=0x7d) is the
// fallback that resets a hung UEFI/menu/DarwinBoot run back to Android.
//
#define WDT_MODE_KEY                   0x22000000

//
// RESTART register / key: a bounded watchdog policy may pet the LK watchdog
// with MmioWrite32 (0x1C00A008, 0x1971) but must stop after its deadline.
//
#define WDT_RESTART_REG                0x1C00A008
#define WDT_RESTART_KEY                0x1971

#endif /* _PLATFORM_REGISTERS_H_ */
