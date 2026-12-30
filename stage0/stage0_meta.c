/*
  TB375FC Stage 0 - metadata block.

  The values below are placeholders: ci/make-bootimg-stage0.py finds the magic
  in stage0.bin, overwrites every address field with the ones of the composed
  kernel stream and recomputes the CRC.  An unpatched blob therefore fails
  meta_valid() (crc32 == 0) and Stage 0 halts instead of jumping anywhere.

  SPDX-License-Identifier: BSD-2-Clause-Patent
*/

#include "stage0.h"

_Static_assert(sizeof(struct stage0_meta) == STAGE0_META_SIZE,
               "stage0_meta layout changed: update ci/make-bootimg-stage0.py");
_Static_assert(offsetof(struct stage0_meta, load_base) == 16, "meta layout");
_Static_assert(offsetof(struct stage0_meta, shim_entry) == 24, "meta layout");
_Static_assert(offsetof(struct stage0_meta, shim_payload) == 32, "meta layout");
_Static_assert(offsetof(struct stage0_meta, android_addr) == 40, "meta layout");
_Static_assert(offsetof(struct stage0_meta, android_size) == 48, "meta layout");
_Static_assert(offsetof(struct stage0_meta, android_image_size) == 56, "meta layout");
_Static_assert(offsetof(struct stage0_meta, android_entry_off) == 64, "meta layout");
_Static_assert(offsetof(struct stage0_meta, flags) == 68, "meta layout");
_Static_assert(offsetof(struct stage0_meta, fb_base) == 72, "meta layout");
_Static_assert(offsetof(struct stage0_meta, fb_width) == 80, "meta layout");
_Static_assert(offsetof(struct stage0_meta, fb_height) == 84, "meta layout");
_Static_assert(offsetof(struct stage0_meta, fb_stride) == 88, "meta layout");
_Static_assert(offsetof(struct stage0_meta, timeout_ms) == 92, "meta layout");
_Static_assert(offsetof(struct stage0_meta, fdt_hint) == 96, "meta layout");

const struct stage0_meta __stage0_meta
  __attribute__((section(".stage0.meta"), used)) = {
  .magic              = STAGE0_META_MAGIC,
  .version            = STAGE0_META_VERSION,
  .crc32              = 0,           /* patched by the packer */
  .load_base          = 0x40000000ull,
  .shim_entry         = 0x40000040ull,
  .shim_payload       = 0x40000150ull,
  .android_addr       = 0,
  .android_size       = 0,
  .android_image_size = 0,
  .android_entry_off  = 0,
  .flags              = STAGE0_FLAG_SKIP_MENU,
  .fb_base            = 0xFC16F000ull,
  .fb_width           = 2944,
  .fb_height          = 1840,
  .fb_stride          = 11776,
  .timeout_ms         = 5000,
  .fdt_hint           = 0x47C80000ull,
};
