/*
  TB375FC Stage 0 - freestanding helpers.

  The loops carry an empty asm statement so that no optimisation pass turns
  them into calls to themselves (which -fno-builtin alone does not guarantee
  for a function that is also the implementation of memcpy).

  SPDX-License-Identifier: BSD-2-Clause-Patent
*/

#include "stage0.h"

void *stage0_memcpy(void *dst, const void *src, size_t n)
{
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;

  while (n-- != 0) {
    *d++ = *s++;
    __asm__ volatile("");
  }
  return dst;
}

void *stage0_memset(void *dst, int value, size_t n)
{
  uint8_t *d = (uint8_t *)dst;

  while (n-- != 0) {
    *d++ = (uint8_t)value;
    __asm__ volatile("");
  }
  return dst;
}

size_t stage0_strlen(const char *s)
{
  size_t n = 0;

  while (s[n] != '\0') {
    n++;
  }
  return n;
}

int stage0_memcmp(const void *a, const void *b, size_t n)
{
  const uint8_t *x = (const uint8_t *)a;
  const uint8_t *y = (const uint8_t *)b;

  while (n-- != 0) {
    if (*x != *y) {
      return (int)*x - (int)*y;
    }
    x++;
    y++;
  }
  return 0;
}

int stage0_strncmp(const char *a, const char *b, size_t n)
{
  while (n-- != 0) {
    if (*a != *b) {
      return (int)(uint8_t)*a - (int)(uint8_t)*b;
    }
    if (*a == '\0') {
      return 0;
    }
    a++;
    b++;
  }
  return 0;
}

/* CRC-32 (IEEE 802.3, reflected, same as zlib.crc32) without a table. */
uint32_t stage0_crc32(const void *data, size_t len)
{
  const uint8_t *p = (const uint8_t *)data;
  uint32_t crc = 0xFFFFFFFFu;

  for (size_t i = 0; i < len; i++) {
    crc ^= p[i];
    for (int bit = 0; bit < 8; bit++) {
      uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
      crc = (crc >> 1) ^ (0xEDB88320u & mask);
    }
  }
  return ~crc;
}

/* The compiler may still emit these for structure copies; keep them local. */
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int value, size_t n);
int memcmp(const void *a, const void *b, size_t n);

void *memcpy(void *dst, const void *src, size_t n)
{
  return stage0_memcpy(dst, src, n);
}

void *memset(void *dst, int value, size_t n)
{
  return stage0_memset(dst, value, n);
}

int memcmp(const void *a, const void *b, size_t n)
{
  return stage0_memcmp(a, b, n);
}
