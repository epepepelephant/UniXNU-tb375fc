/*
  TB375FC Stage 0 - boot menu between the stock Android kernel and our UEFI.

  Stage 0 is a small position-independent blob that the boot-image packer
  (ci/make-bootimg-stage0.py) appends to the kernel stream of boot_a, right
  behind the UEPL payload container and in front of an unmodified copy of the
  stock Android Image.  LK inflates the whole stream to kernel_addr
  (0x40000000) and branches to its first byte, which the packer patches to
  "b stage0".

  Stage 0 decides:
    - default / timeout / any failure      -> chain the embedded stock Image
    - user selects "MACOS"                 -> enter BootShim -> UEFI FD
    - user selects "FASTBOOT"              -> TOPRGU reboot-mode 3 + reset

  Nothing here is inherited from another project: the register facts (PMIF
  SWINF2 read of MT6363 TOPSTATUS, KPD KP_MEM1, TOPRGU RESTART, the LK
  framebuffer at 0xFC16F000) come from the project's own hardware notes
  (docs/hardware-and-unlock.md, docs/prior-art-bootmenu-tb375fc.md).

  SPDX-License-Identifier: BSD-2-Clause-Patent
*/

#ifndef TB375FC_STAGE0_H
#define TB375FC_STAGE0_H

#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Packer-provided metadata                                            */
/* ------------------------------------------------------------------ */

#define STAGE0_META_MAGIC    "S0META01"
#define STAGE0_META_VERSION  1u
#define STAGE0_META_SIZE     128u

/* Bytes the packer reserves for Stage 0 inside the kernel stream. */
#define STAGE0_SLOT_SIZE     0x10000u
#define STAGE0_STACK_SIZE    0x2000u

/* Where the metadata block sits inside stage0.bin (stage0.ld pins it). */
#define STAGE0_META_OFFSET   0x400u

/* Targets returned by stage0_main() / stored in g_stage0_plan.target. */
#define STAGE0_TARGET_ANDROID  0u
#define STAGE0_TARGET_UEFI     1u
#define STAGE0_TARGET_FASTBOOT 2u

/* struct stage0_meta.flags */
#define STAGE0_FLAG_SKIP_MENU   (1u << 0) /* chain Android, never draw      */
#define STAGE0_FLAG_NO_FASTBOOT (1u << 1) /* two-entry menu                 */
#define STAGE0_FLAG_NO_DRAW     (1u << 2) /* decide without the framebuffer */

/*
  Patched in place by the packer; every address is absolute in the inflated
  kernel stream.  The layout is frozen: ci/make-bootimg-stage0.py encodes it
  as struct '<8sIIQQQQQQIIQIIIIQ24s' and stage0_meta.c static-asserts it.

    off  size  field
      0     8  magic "S0META01"
      8     4  version
     12     4  crc32 (IEEE, over bytes 16..127)
     16     8  load_base           0x40000000
     24     8  shim_entry          FD_BASE + 0x40 (BootShim _Start)
     32     8  shim_payload        FD_BASE + 0x150 (FD source == payload)
     40     8  android_addr        embedded stock Image
     48     8  android_size        inflated byte count to copy
     56     8  android_image_size  ARM64 header image_size (BSS tail)
     64     4  android_entry_off   0
     68     4  flags
     72     8  fb_base             framebuffer fallback
     80     4  fb_width
     84     4  fb_height
     88     4  fb_stride
     92     4  timeout_ms
     96     8  fdt_hint            0x47c80000
    104    24  reserved
*/
struct stage0_meta {
  char     magic[8];
  uint32_t version;
  uint32_t crc32;
  uint64_t load_base;
  uint64_t shim_entry;
  uint64_t shim_payload;
  uint64_t android_addr;
  uint64_t android_size;
  uint64_t android_image_size;
  uint32_t android_entry_off;
  uint32_t flags;
  uint64_t fb_base;
  uint32_t fb_width;
  uint32_t fb_height;
  uint32_t fb_stride;
  uint32_t timeout_ms;
  uint64_t fdt_hint;
  uint8_t  reserved[24];
};

extern const struct stage0_meta __stage0_meta;

/* ------------------------------------------------------------------ */
/* Decision handed to the assembly stub                                */
/* ------------------------------------------------------------------ */

/*
  Written by stage0_main(), consumed by stage0_entry.S.  The offsets below
  are duplicated as .equ constants in stage0_entry.S and static-asserted in
  stage0_main.c.
*/
struct stage0_plan {
  uint32_t target;      /*  0 */
  uint32_t reserved;    /*  4 */
  uint64_t src;         /*  8  android image source                     */
  uint64_t size;        /* 16  bytes to copy                           */
  uint64_t image_size;  /* 24  bytes to zero behind the copy           */
  uint64_t entry;       /* 32  absolute Android entry                  */
  uint64_t shim_entry;  /* 40  BootShim _Start                         */
  uint64_t shim_payload;/* 48  FD source handed to BootShim in x1      */
};

extern struct stage0_plan g_stage0_plan;

/*
  The LK handoff saved by stage0_entry.S before anything else runs:
    [0] x0 (device tree)  [1] x1  [2] x2  [3] x3
    [4] sp                [5] daif [6] CurrentEL [7] sctlr_el1
*/
extern uint64_t stage0_ctx[8];

/* ------------------------------------------------------------------ */
/* What Stage 0 learned from LK's device tree                         */
/* ------------------------------------------------------------------ */

struct stage0_fdt_info {
  int      valid;        /* an FDT was found and parsed                */
  uint64_t fdt_addr;     /* where it was found                         */
  int      has_boot_mode;
  uint32_t boot_mode;    /* /chosen/atag,boot word 2: 0 normal, 2 rec  */
  int      non_normal;   /* recovery / charger / factory in bootargs    */
  uint64_t fb_base;      /* 0 when the tree does not say               */
  uint32_t fb_size;
  uint32_t fb_width;
  uint32_t fb_height;
  uint32_t fb_stride;
};

/* ------------------------------------------------------------------ */
/* HAL (implemented in stage0_*.c, mocked by the host test)            */
/* ------------------------------------------------------------------ */

uint64_t stage0_time_ms(void);
void     stage0_wdt_pet(void);
uint32_t stage0_keys_raw(void);          /* bitmask, see stage0_keys.c   */
void     stage0_fdt_probe(struct stage0_fdt_info *out);
int      stage0_fb_init(const struct stage0_fdt_info *fdt,
                        const struct stage0_meta *meta);
void     stage0_fb_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        uint32_t bgrx);
void     stage0_fb_text(uint32_t x, uint32_t y, const char *text,
                        uint32_t bgrx, uint32_t scale);
void     stage0_fb_flush(void);
uint32_t stage0_fb_width(void);
uint32_t stage0_fb_height(void);
uint32_t stage0_wdt_mode(void);
void     stage0_reboot_fastboot(void);

/* Keys reported by stage0_keys_raw(). */
#define STAGE0_KEY_VOL_UP   (1u << 0)
#define STAGE0_KEY_VOL_DOWN (1u << 1)
#define STAGE0_KEY_POWER    (1u << 2)
#define STAGE0_KEY_ALL      (STAGE0_KEY_VOL_UP | STAGE0_KEY_VOL_DOWN | STAGE0_KEY_POWER)

/* Freestanding helpers (stage0_lib.c). */
void   *stage0_memcpy(void *dst, const void *src, size_t n);
void   *stage0_memset(void *dst, int value, size_t n);
size_t  stage0_strlen(const char *s);
int     stage0_strncmp(const char *a, const char *b, size_t n);
int     stage0_memcmp(const void *a, const void *b, size_t n);
uint32_t stage0_crc32(const void *data, size_t len);

/* Entry point called by the assembly stub. */
int stage0_main(void);

#endif /* TB375FC_STAGE0_H */
