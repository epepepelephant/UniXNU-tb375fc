/**
  Copyright (c) 2011-2012, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/MemoryMapHelperLib.h>
#include <Library/PlatformSecLib.h>

//
// WATCHDOG POLICY (our integration, 2026-12-27):
//
// LK hands the board off with TOPRGU already armed (MODE=0x7d, ~30 s). That
// watchdog is the safety net that resets a hung UEFI/menu/DarwinBoot run back
// to Android. The original sdljwk PlatformSec.c called DisableWatchDogTimer(),
// which wrote WDT_MODE=0x22000000 (disable) to 0x1C00A000; that leaves a
// hang with no way back except pulling USB/long-pressing power. Do NOT
// restore that write.
//
// Keep the LK watchdog armed here. Any later UEFI watchdog policy (e.g. a
// bounded menu pet loop) must only write the RESTART key to 0x1C00A008
// (0x1971) and must stop petting after a fixed deadline so a hung system
// still resets itself. Never program MODE=0x22000081 (hang without reset);
// LK's 0x7d mode resets cleanly (AEE dump / pstore retained).
//

VOID
PlatformInitialize ()
{
  EFI_MEMORY_REGION_DESCRIPTOR FbRegion;

  //
  // Workaround: do NOT touch the watchdog here; LK's armed TOPRGU must stay
  // live so a firmware hang returns to Android automatically.
  //

  // Bring-up visual heartbeat: paint a 16-row cyan bar at top of the
  // "Display Reserved" window so SEC entry is immediately visible even if
  // DXE stops later.
  if (!EFI_ERROR (LocateMemoryRegionByName ("Display Reserved", &FbRegion))) {
    volatile UINT32 *Px = (volatile UINT32 *)(UINTN)FbRegion.Address;
    for (UINTN i = 0; i < 2944U * 16U; i++) {
      Px[i] = 0xFF00FFFFU;
    }
  }
}
