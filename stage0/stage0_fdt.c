/*
  TB375FC Stage 0 - read-only device tree access.

  Stage 0 never modifies LK's tree (the stock kernel must find it exactly as LK
  built it).  It only looks for:

    /chosen/atag,boot                  LK boot mode, word 2 (0 normal, 2 recovery)
    /chosen/bootargs                   recovery / charger / factory detection
    /chosen/atag,videolfb-*           framebuffer base and size

  The tree is taken from x0 when that looks like an FDT, otherwise the LK tags
  window is scanned - the same window our UEFI's Tb375fcFdtHob searches
  (0x47C00000..0x48000000), because LK's tags_addr is 0x47C80000 and the exact
  address x0 carries has not been confirmed on this unit.

  SPDX-License-Identifier: BSD-2-Clause-Patent
*/

#include "stage0.h"
#include "stage0_io.h"

#define FDT_MAGIC            0xD00DFEEDu
#define FDT_BEGIN_NODE       1u
#define FDT_END_NODE         2u
#define FDT_PROP             3u
#define FDT_NOP              4u
#define FDT_END              9u
#define FDT_MAX_SIZE         0x00400000u

#define FDT_SCAN_START       0x47C00000ull
#define FDT_SCAN_END         0x48000000ull
#define FDT_SCAN_STEP        8ull

#define FDT_MAX_DEPTH        8

struct fdt_header {
  uint32_t magic;
  uint32_t totalsize;
  uint32_t off_dt_struct;
  uint32_t off_dt_strings;
  uint32_t off_mem_rsvmap;
  uint32_t version;
  uint32_t last_comp_version;
  uint32_t boot_cpuid_phys;
  uint32_t size_dt_strings;
  uint32_t size_dt_struct;
};

static uint32_t be32(const void *p)
{
  const uint8_t *b = (const uint8_t *)p;

  return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
         ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

static int fdt_looks_valid(uint64_t address)
{
  const struct fdt_header *h = (const struct fdt_header *)(uintptr_t)address;
  uint32_t totalsize;
  uint32_t off_struct;
  uint32_t size_struct;
  uint32_t off_strings;
  uint32_t size_strings;

  if (be32(&h->magic) != FDT_MAGIC) {
    return 0;
  }
  totalsize = be32(&h->totalsize);
  if (totalsize < 0x100u || totalsize > FDT_MAX_SIZE || (totalsize & 3u) != 0) {
    return 0;
  }
  if (be32(&h->version) < 16u) {
    return 0;
  }
  off_struct = be32(&h->off_dt_struct);
  size_struct = be32(&h->size_dt_struct);
  off_strings = be32(&h->off_dt_strings);
  size_strings = be32(&h->size_dt_strings);
  if (off_struct >= totalsize || size_struct > totalsize - off_struct) {
    return 0;
  }
  if (off_strings >= totalsize || size_strings > totalsize - off_strings) {
    return 0;
  }
  return 1;
}

static uint64_t fdt_find(uint64_t hint)
{
  if (hint != 0 && fdt_looks_valid(hint)) {
    return hint;
  }
  for (uint64_t a = FDT_SCAN_START; a < FDT_SCAN_END; a += FDT_SCAN_STEP) {
    if (fdt_looks_valid(a)) {
      return a;
    }
  }
  return 0;
}

/* Split "/chosen" style paths; returns the number of components. */
static int path_split(const char *path, const char **parts, int max)
{
  int n = 0;

  while (*path == '/') {
    path++;
  }
  while (*path != '\0' && n < max) {
    parts[n++] = path;
    while (*path != '\0' && *path != '/') {
      path++;
    }
    if (*path == '/') {
      path++;
    }
  }
  return n;
}

static size_t fdt_strnlen(const uint8_t *p, const uint8_t *end)
{
  size_t n = 0;
  size_t max = (size_t)(end - p);

  while (n < max && p[n] != '\0') {
    n++;
  }
  return n;
}

static size_t part_len(const char *p)
{
  size_t n = 0;

  while (p[n] != '\0' && p[n] != '/') {
    n++;
  }
  return n;
}

/* Returns the offset of the node's FDT_BEGIN_NODE token, or -1. */
static int fdt_path_offset(const void *fdt, const char *path)
{
  const struct fdt_header *h = (const struct fdt_header *)fdt;
  const uint8_t *base = (const uint8_t *)fdt;
  const uint8_t *p = base + be32(&h->off_dt_struct);
  const uint8_t *end = p + be32(&h->size_dt_struct);
  const char *parts[FDT_MAX_DEPTH];
  int want = path_split(path, parts, FDT_MAX_DEPTH);
  int depth = 0;

  while (p + 4 <= end) {
    uint32_t token = be32(p);

    p += 4;
    if (token == FDT_BEGIN_NODE) {
      const char *name = (const char *)p;
      size_t max_len = (size_t)(end - p);
      size_t len = fdt_strnlen(p, end);
      size_t advance;
      int match = 0;

      if (len == max_len) {
        return -1;
      }
      advance = (len + 4u) & ~3u;
      if (advance < len || max_len < advance) {
        return -1;
      }

      /*
        depth 0 is the root node (empty name) and is never compared, so the
        component index is depth - 1.
      */
      if (depth >= 1 && depth <= want) {
        match = (part_len(parts[depth - 1]) == len &&
                 stage0_strncmp(parts[depth - 1], name, len) == 0);
      }
      if (match && depth == want) {
        return (int)(p - 4 - base);
      }
      depth++;
      p += advance;
    } else if (token == FDT_END_NODE) {
      if (depth > 0) {
        depth--;
      }
    } else if (token == FDT_PROP) {
      uint32_t len;
      uint32_t padded;

      if ((size_t)(end - p) < 8u) {
        return -1;
      }
      len = be32(p);
      if (len > (uint32_t)(end - (p + 8))) {
        return -1;
      }
      padded = (len + 3u) & ~3u;
      if (padded < len || (size_t)(end - (p + 8)) < padded) {
        return -1;
      }
      p += 8u + padded;
    } else if (token == FDT_NOP) {
      /* nothing */
    } else if (token == FDT_END) {
      break;
    } else {
      return -1;
    }
  }
  return -1;
}

/*
  Find a property of the node that starts at node_off.  Returns the value
  pointer (inside the blob) and its length, or NULL.
*/
static const void *fdt_get_prop(const void *fdt, int node_off, const char *name,
                                uint32_t *out_len)
{
  const struct fdt_header *h = (const struct fdt_header *)fdt;
  const uint8_t *base = (const uint8_t *)fdt;
  const char *strings = (const char *)base + be32(&h->off_dt_strings);
  uint32_t size_strings = be32(&h->size_dt_strings);
  const uint8_t *p = base + node_off;
  const uint8_t *end = base + be32(&h->off_dt_struct) + be32(&h->size_dt_struct);
  int depth = 0;

  if (node_off < 0) {
    return NULL;
  }

  while (p + 4 <= end) {
    uint32_t token = be32(p);

    p += 4;
    if (token == FDT_BEGIN_NODE) {
      size_t max_len = (size_t)(end - p);
      size_t len = fdt_strnlen(p, end);
      size_t advance;

      if (len == max_len) {
        return NULL;
      }
      advance = (len + 4u) & ~3u;
      if (advance < len || max_len < advance) {
        return NULL;
      }
      depth++;
      p += advance;
    } else if (token == FDT_END_NODE) {
      depth--;
      if (depth <= 0) {
        return NULL;
      }
    } else if (token == FDT_PROP) {
      uint32_t len;
      uint32_t nameoff;
      uint32_t padded;
      const uint8_t *value;

      if ((size_t)(end - p) < 8u) {
        return NULL;
      }
      len = be32(p);
      nameoff = be32(p + 4);
      value = p + 8;
      if (len > (uint32_t)(end - value)) {
        return NULL;
      }
      padded = (len + 3u) & ~3u;
      if (padded < len || (size_t)(end - value) < padded) {
        return NULL;
      }

      {
        size_t name_len = stage0_strlen(name);

        if (depth == 1 && nameoff < size_strings &&
            (size_t)(size_strings - nameoff) >= name_len + 1u &&
            stage0_strncmp(strings + nameoff, name, name_len + 1u) == 0) {
          if (out_len != NULL) {
            *out_len = len;
          }
          return value;
        }
      }
      p = value + padded;
    } else if (token == FDT_NOP) {
      /* nothing */
    } else {
      return NULL;
    }
  }
  return NULL;
}

static int fdt_u32(const void *fdt, int node_off, const char *name, uint32_t *out)
{
  uint32_t len = 0;
  const void *v = fdt_get_prop(fdt, node_off, name, &len);

  if (v == NULL || len < 4) {
    return -1;
  }
  *out = be32(v);
  return 0;
}

/* The framebuffer properties LK writes into /chosen; names differ by LK build. */
static const char fb_base_low_names[][32] = {
  "atag,videolfb-fb_base_l", "atag,videolfb-fb_base", "fb_base_l", ""
};
static const char fb_base_high_names[][32] = {
  "atag,videolfb-fb_base_h", "fb_base_h", ""
};
static const char fb_size_names[][32] = {
  "atag,videolfb-vramSize", "atag,videolfb-vramsize", "vramSize", ""
};

static uint32_t fdt_first_u32(const void *fdt, int node_off,
                              const char (*names)[32], int *found)
{
  for (int i = 0; names[i][0] != '\0'; i++) {
    uint32_t value = 0;

    if (fdt_u32(fdt, node_off, names[i], &value) == 0) {
      *found = 1;
      return value;
    }
  }
  return 0;
}

static int is_bootarg_space(char c)
{
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\0';
}

static int bootargs_say_non_normal(const char *args, uint32_t len)
{
  static const char words[][16] = {
    "recovery", "charger", "factory", "ftm", ""
  };

  for (int i = 0; words[i][0] != '\0'; i++) {
    size_t wlen = stage0_strlen(words[i]);

    for (uint32_t off = 0; off + wlen <= len; off++) {
      if (stage0_strncmp(args + off, words[i], wlen) == 0) {
        return 1;
      }
    }
  }

  for (uint32_t off = 0; off + 4u <= len; off++) {
    if ((off == 0 || is_bootarg_space(args[off - 1])) &&
        stage0_strncmp(args + off, "meta", 4u) == 0 &&
        (off + 4u == len || is_bootarg_space(args[off + 4u]))) {
      return 1;
    }
  }
  return 0;
}

void stage0_fdt_probe(struct stage0_fdt_info *out)
{
  uint64_t address = fdt_find(out->fdt_addr);
  const void *fdt;
  int chosen;
  uint32_t len = 0;
  const void *prop;

  stage0_memset(out, 0, sizeof(*out));
  if (address == 0) {
    return;
  }

  fdt = (const void *)(uintptr_t)address;
  out->valid = 1;
  out->fdt_addr = address;

  chosen = fdt_path_offset(fdt, "/chosen");
  if (chosen < 0) {
    return;
  }

  prop = fdt_get_prop(fdt, chosen, "atag,boot", &len);
  if (prop != NULL && len >= 12) {
    out->has_boot_mode = 1;
    out->boot_mode = be32((const uint8_t *)prop + 8);
  }

  prop = fdt_get_prop(fdt, chosen, "bootargs", &len);
  if (prop != NULL && len > 0) {
    out->non_normal = bootargs_say_non_normal((const char *)prop, len);
  }

  {
    int found_low = 0;
    int found_high = 0;
    int found_size = 0;
    uint32_t low = fdt_first_u32(fdt, chosen, fb_base_low_names, &found_low);
    uint32_t high = fdt_first_u32(fdt, chosen, fb_base_high_names, &found_high);
    uint32_t size = fdt_first_u32(fdt, chosen, fb_size_names, &found_size);

    if (found_low) {
      out->fb_base = ((uint64_t)(found_high ? high : 0) << 32) | low;
    }
    if (found_size) {
      out->fb_size = size;
    }
  }
}
