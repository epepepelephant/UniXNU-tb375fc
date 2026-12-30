/*
  TB375FC Stage 0 - hardware keys.

  Two sources, both active low:

    volume up / power   MT6363 TOPSTATUS, read over SPMI through the PMIF
                        (0x1CC04000) SWINF2 read channel.
    volume down         KPD KP_MEM1 bit 0 at 0x1C00E004.

  The PMIF sequence (poll +0x8A8 for the channel state, write the request word
  to +0x880, wait for state 6, read +0x894, write 1 to +0x8A4, wait for state 0)
  and the bit assignment (bit 3 = volume up, bit 1 = power) are the register
  facts djpallax measured on this very device from UEFI.  This file is an
  independent implementation of those facts; it still has to be confirmed on
  the unit from Stage 0 (EL1 behind GenieZone, MMU off), because the PMIF may
  be left in a different state by LK.

  A failed read is not an error: Stage 0 then simply sees no key, and the menu
  times out into Android.

  SPDX-License-Identifier: BSD-2-Clause-Patent
*/

#include "stage0.h"
#include "stage0_io.h"

#define PMIF_BASE            0x1CC04000ull
#define PMIF_CTRL            0x000u
#define PMIF_SWINF2          0x880u
#define PMIF_RDATA           0x894u
#define PMIF_DONE            0x8A4u
#define PMIF_STATUS          0x8A8u

/* SPMI read of MT6363 TOPSTATUS: slave id, register and the read opcode. */
#define PMIF_TOPSTATUS_REQ   0xC400001Eu

#define PMIF_STATE_IDLE      0u
#define PMIF_STATE_DONE      6u
#define PMIF_POLL_LIMIT      20000u

#define KPD_BASE             0x1C00E000ull
#define KPD_MEM1             0x004u

#define TOPSTATUS_VOL_UP     (1u << 3)
#define TOPSTATUS_POWER      (1u << 1)

static int pmif_wait_state(uint32_t state)
{
  for (uint32_t i = 0; i < PMIF_POLL_LIMIT; i++) {
    if (((mmio_read32(PMIF_BASE + PMIF_STATUS) >> 1) & 7u) == state) {
      return 0;
    }
  }
  return -1;
}

static int pmif_read_topstatus(uint32_t *value)
{
  uint32_t raw;

  if ((mmio_read32(PMIF_BASE + PMIF_CTRL) & 1u) == 0) {
    return -1;
  }
  if (pmif_wait_state(PMIF_STATE_IDLE) != 0) {
    return -1;
  }

  mmio_write32(PMIF_BASE + PMIF_SWINF2, PMIF_TOPSTATUS_REQ);
  if (pmif_wait_state(PMIF_STATE_DONE) != 0) {
    return -1;
  }
  raw = mmio_read32(PMIF_BASE + PMIF_RDATA);
  mmio_write32(PMIF_BASE + PMIF_DONE, 1u);
  if (pmif_wait_state(PMIF_STATE_IDLE) != 0) {
    return -1;
  }
  if (raw == 0xFFu) {
    return -1;
  }

  *value = raw;
  return 0;
}

uint32_t stage0_keys_raw(void)
{
  uint32_t keys = 0;
  uint32_t topstatus = 0;

  if (pmif_read_topstatus(&topstatus) == 0) {
    if ((topstatus & TOPSTATUS_VOL_UP) == 0) {
      keys |= STAGE0_KEY_VOL_UP;
    }
    if ((topstatus & TOPSTATUS_POWER) == 0) {
      keys |= STAGE0_KEY_POWER;
    }
  }

  if ((mmio_read32(KPD_BASE + KPD_MEM1) & 1u) == 0) {
    keys |= STAGE0_KEY_VOL_DOWN;
  }

  return keys;
}
