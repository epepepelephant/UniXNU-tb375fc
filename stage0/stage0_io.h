/*
  TB375FC Stage 0 - MMIO helpers.

  Stage 0 runs with the MMU off, so every device access is a plain 32-bit
  load/store; no mapping, no barriers beyond the ones the callers add.

  SPDX-License-Identifier: BSD-2-Clause-Patent
*/

#ifndef TB375FC_STAGE0_IO_H
#define TB375FC_STAGE0_IO_H

#include <stdint.h>

static inline void mmio_write32(uint64_t address, uint32_t value)
{
  *(volatile uint32_t *)(uintptr_t)address = value;
}

static inline uint32_t mmio_read32(uint64_t address)
{
  return *(volatile const uint32_t *)(uintptr_t)address;
}

static inline void stage0_spin(uint32_t loops)
{
  while (loops-- != 0) {
    __asm__ volatile("nop");
  }
}

#endif /* TB375FC_STAGE0_IO_H */
