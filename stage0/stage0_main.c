/*
  TB375FC Stage 0 - decision and menu.

  Order of decisions (the same shape the Snapdragon Stage 0 projects use, with
  MTK register access instead of a PMIC SDAM):

    1. metadata broken                  -> halt (the packer must never emit this)
    2. LK did not hand over a device tree, or it says recovery / charger /
       factory                            -> chain Android, draw nothing
    3. STAGE0_FLAG_SKIP_MENU / NO_DRAW   -> chain Android
    4. menu, 5 s countdown, default Android
    5. anything unexpected               -> chain Android

  Nothing in this file can leave the device without a booting system: every
  failure path ends on the Android chain, which restores LK's registers and
  the stock Image byte-for-byte.

  SPDX-License-Identifier: BSD-2-Clause-Patent
*/

#include "stage0.h"
#include "stage0_io.h"

_Static_assert(offsetof(struct stage0_plan, target) == 0, "plan layout");
_Static_assert(offsetof(struct stage0_plan, src) == 8, "plan layout");
_Static_assert(offsetof(struct stage0_plan, size) == 16, "plan layout");
_Static_assert(offsetof(struct stage0_plan, image_size) == 24, "plan layout");
_Static_assert(offsetof(struct stage0_plan, entry) == 32, "plan layout");
_Static_assert(offsetof(struct stage0_plan, shim_entry) == 40, "plan layout");
_Static_assert(offsetof(struct stage0_plan, shim_payload) == 48, "plan layout");

struct stage0_plan g_stage0_plan;

/* Colours are 0x00RRGGBB; stage0_fb_rect adds the 0xFF alpha byte. */
#define COLOR_BACKGROUND  0x00101820u
#define COLOR_TITLE       0x00E8E8E8u
#define COLOR_ITEM        0x0090A0B0u
#define COLOR_SELECTED    0x00FFD040u
#define COLOR_HINT        0x00707880u

#define MENU_POLL_MS      25u
#define MENU_MAX_ITEMS    3

static const char g_menu_labels[MENU_MAX_ITEMS][32] = {
  "ANDROID  (STOCK KERNEL)",
  "MACOS  (UEFI)",
  "FASTBOOT  (LK)",
};

static const uint32_t g_menu_targets[MENU_MAX_ITEMS] = {
  STAGE0_TARGET_ANDROID,
  STAGE0_TARGET_UEFI,
  STAGE0_TARGET_FASTBOOT,
};

struct key_filter {
  uint32_t seen;
  uint32_t stable;
  int      armed;
};

static void plan_fill(const struct stage0_meta *meta, uint32_t target)
{
  g_stage0_plan.target = target;
  g_stage0_plan.reserved = 0;
  g_stage0_plan.src = meta->android_addr;
  g_stage0_plan.size = meta->android_size;
  g_stage0_plan.image_size = (meta->android_image_size > meta->android_size)
                               ? meta->android_image_size
                               : meta->android_size;
  g_stage0_plan.entry = meta->load_base + meta->android_entry_off;
  g_stage0_plan.shim_entry = meta->shim_entry;
  g_stage0_plan.shim_payload = meta->shim_payload;
}

static void delay_ms(uint32_t ms)
{
  uint64_t start = stage0_time_ms();
  uint64_t prev = start;
  uint32_t stalled = 0;

  for (;;) {
    uint64_t now = stage0_time_ms();

    if (now - start >= ms) {
      break;
    }
    if (now == prev) {
      if (++stalled > 100000u) {
        break;
      }
    } else {
      prev = now;
      stalled = 0;
    }
    stage0_wdt_pet();
    stage0_spin(1000);
  }
}

static void halt_forever(void)
{
  /*
    Never pet the watchdog on a fatal metadata error: ask LK for fastboot
    first, and if PSCI returns, mask interrupts and wait for TOPRGU (~30 s)
    to reset the SoC.
  */
  stage0_reboot_fastboot();
  __asm__ volatile("msr daifset, #0xf" : : : "memory");
  for (;;) {
    __asm__ volatile("wfi" : : : "memory");
  }
}

static int meta_valid(const struct stage0_meta *meta)
{
  uint64_t meta_addr = (uint64_t)(uintptr_t)&__stage0_meta;
  uint64_t stage0_base;
  uint64_t stage0_end;
  uint64_t image_size;
  uint64_t dst_end;
  uint64_t src_end;
  uint32_t crc;

  if (stage0_memcmp(meta->magic, STAGE0_META_MAGIC, 8) != 0) {
    return 0;
  }
  if (meta->version != STAGE0_META_VERSION) {
    return 0;
  }
  crc = stage0_crc32((const uint8_t *)meta + 16, STAGE0_META_SIZE - 16);
  if (crc != meta->crc32) {
    return 0;
  }
  if (meta->load_base == 0 || meta->android_addr == 0 || meta->android_size == 0) {
    return 0;
  }
  if (meta->shim_entry == 0 || meta->shim_payload == 0) {
    return 0;
  }
  if ((meta->load_base & 7u) != 0 || (meta->android_addr & 7u) != 0 ||
      (meta->android_entry_off & 7u) != 0) {
    return 0;
  }
  if (meta_addr < STAGE0_META_OFFSET) {
    return 0;
  }
  stage0_base = meta_addr - STAGE0_META_OFFSET;
  if (STAGE0_SLOT_SIZE > UINT64_MAX - stage0_base) {
    return 0;
  }
  stage0_end = stage0_base + STAGE0_SLOT_SIZE;

  image_size = (meta->android_image_size > meta->android_size)
                 ? meta->android_image_size
                 : meta->android_size;
  if (meta->android_entry_off >= meta->android_size) {
    return 0;
  }
  if (image_size > UINT64_MAX - meta->load_base) {
    return 0;
  }
  dst_end = meta->load_base + image_size;
  if (meta->android_size > UINT64_MAX - meta->android_addr) {
    return 0;
  }
  src_end = meta->android_addr + meta->android_size;

  /*
    The Android copy must not touch its own source, and it must not touch this
    blob (the copy loop runs from here).  The packer enforces both; checking
    again costs nothing and turns a packing bug into a reset instead of a
    corrupted boot.
  */
  if (stage0_base < dst_end) {
    return 0;
  }
  if (meta->android_addr < dst_end) {
    return 0;
  }
  if (meta->android_addr < stage0_end && src_end > stage0_base) {
    return 0;
  }
  return 1;
}

/* Two identical samples 25 ms apart, and a release between two presses. */
static uint32_t key_filter_step(struct key_filter *filter, uint32_t raw)
{
  if (raw != filter->seen) {
    filter->seen = raw;
    filter->stable = 0;
    return 0;
  }
  if (filter->stable < 2) {
    filter->stable++;
    if (filter->stable < 2) {
      return 0;
    }
  }
  if (raw == 0) {
    filter->armed = 1;
    return 0;
  }
  if (!filter->armed) {
    return 0;
  }
  filter->armed = 0;
  return raw;
}

static void draw_menu(int count, int selected, uint32_t left_ms)
{
  uint32_t width = stage0_fb_width();
  uint32_t height = stage0_fb_height();
  uint32_t scale = height / 120;          /* ~15 on 1840 lines */
  uint32_t line = 9 * scale;
  uint32_t top;
  char countdown[32];
  uint32_t seconds = (left_ms + 999u) / 1000u;
  uint32_t pos = 0;

  if (scale < 2) {
    scale = 2;
    line = 9 * scale;
  }
  top = (height > 8 * line) ? (height - 8 * line) / 2 : 0;

  stage0_fb_rect(0, 0, width, height, COLOR_BACKGROUND);
  stage0_fb_text(scale * 8, top, "TB375FC BOOT MENU", COLOR_TITLE, scale);
  stage0_fb_text(scale * 8, top + line, "VOL+ / VOL- : SELECT    POWER : BOOT",
                 COLOR_HINT, scale);

  for (int i = 0; i < count; i++) {
    uint32_t color = (i == selected) ? COLOR_SELECTED : COLOR_ITEM;

    stage0_fb_text(scale * 8, top + line * (3 + i),
                   (i == selected) ? "> " : "  ", color, scale);
    stage0_fb_text(scale * 8 + 12 * scale, top + line * (3 + i),
                   g_menu_labels[i], color, scale);
  }

  countdown[pos++] = 'A';
  countdown[pos++] = 'U';
  countdown[pos++] = 'T';
  countdown[pos++] = 'O';
  countdown[pos++] = 'B';
  countdown[pos++] = 'O';
  countdown[pos++] = 'O';
  countdown[pos++] = 'T';
  countdown[pos++] = ' ';
  countdown[pos++] = 'I';
  countdown[pos++] = 'N';
  countdown[pos++] = ' ';
  countdown[pos++] = (char)('0' + (seconds / 10u) % 10u);
  countdown[pos++] = (char)('0' + seconds % 10u);
  countdown[pos++] = ' ';
  countdown[pos++] = 'S';
  countdown[pos] = '\0';

  stage0_fb_text(scale * 8, top + line * (4 + count), countdown, COLOR_HINT, scale);
  stage0_fb_flush();
}

static uint32_t run_menu(const struct stage0_meta *meta)
{
  int count = (meta->flags & STAGE0_FLAG_NO_FASTBOOT) ? 2 : MENU_MAX_ITEMS;
  int selected = 0;
  int last_selected = -1;
  uint32_t last_seconds = UINT32_MAX;
  struct key_filter filter = { 0, 0, 0 };
  uint64_t start = stage0_time_ms();
  uint64_t prev_elapsed = 0;
  uint32_t timeout = (meta->timeout_ms != 0) ? meta->timeout_ms : 5000u;
  uint32_t stalled_iters = 0;

  for (;;) {
    uint64_t elapsed = stage0_time_ms() - start;
    uint32_t left;
    uint32_t seconds;
    uint32_t pressed;

    if (elapsed >= timeout) {
      return STAGE0_TARGET_ANDROID;
    }
    if (elapsed == prev_elapsed) {
      if (++stalled_iters >= 8u) {
        return STAGE0_TARGET_ANDROID;
      }
    } else {
      prev_elapsed = elapsed;
      stalled_iters = 0;
    }
    left = timeout - (uint32_t)elapsed;
    seconds = (left + 999u) / 1000u;
    if (selected != last_selected || seconds != last_seconds) {
      draw_menu(count, selected, left);
      last_selected = selected;
      last_seconds = seconds;
    }
    stage0_wdt_pet();

    pressed = key_filter_step(&filter, stage0_keys_raw());
    if (pressed & STAGE0_KEY_VOL_UP) {
      selected = (selected + count - 1) % count;
    } else if (pressed & STAGE0_KEY_VOL_DOWN) {
      selected = (selected + 1) % count;
    } else if (pressed & STAGE0_KEY_POWER) {
      uint32_t target = g_menu_targets[selected];

      if (target == STAGE0_TARGET_FASTBOOT) {
        stage0_reboot_fastboot();
        return STAGE0_TARGET_ANDROID;   /* PSCI refused: fall back */
      }
      return target;
    }

    delay_ms(MENU_POLL_MS);
  }
}

int stage0_main(void)
{
  const struct stage0_meta *meta = &__stage0_meta;
  struct stage0_fdt_info fdt;
  uint32_t target;

  /* Every early return below is "chain Android". */
  plan_fill(meta, STAGE0_TARGET_ANDROID);

  if (!meta_valid(meta)) {
    halt_forever();
  }

  fdt.fdt_addr = (stage0_ctx[0] != 0) ? stage0_ctx[0] : meta->fdt_hint;
  stage0_fdt_probe(&fdt);
  if (!fdt.valid) {
    return STAGE0_TARGET_ANDROID;
  }
  if (fdt.non_normal || (fdt.has_boot_mode && fdt.boot_mode != 0)) {
    return STAGE0_TARGET_ANDROID;
  }
  if ((meta->flags & (STAGE0_FLAG_SKIP_MENU | STAGE0_FLAG_NO_DRAW)) != 0) {
    return STAGE0_TARGET_ANDROID;
  }
  if (stage0_fb_init(&fdt, meta) != 0) {
    return STAGE0_TARGET_ANDROID;
  }

  target = run_menu(meta);
  g_stage0_plan.target = target;
  return (int)target;
}
