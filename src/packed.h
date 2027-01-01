// packed.h - files that are part of the compiler in compressed form: the library and the runtimes for other systems. pack.c
// writes them, this reads them.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The table in front of the compressed files. An empty name ends it.
typedef struct {
  char name[24];             // without what follows the first dot
  uint32_t at, packed, size; // where its bytes are behind the table; how many, compressed and not
} PackedFile;

static inline const PackedFile *packed_find(const void *table, const char *name, size_t len) {
  for (const PackedFile *f = table; f->name[0]; f++)
    if (len < sizeof f->name && !memcmp(f->name, name, len) && !f->name[len]) return f;
  return NULL;
}

static inline uint32_t packed_count(const uint8_t **p, uint32_t n) { // see pack.c
  if (n < 15) return n;
  do n += **p;
  while (*(*p)++ == 255);
  return n;
}

// f->size bytes, and 64 zeros behind them. To be freed.
static inline char *packed_text(const void *table, const PackedFile *f) {
  const PackedFile *end = table;
  while (end->name[0]) end++;
  const uint8_t *p = (const uint8_t *)(end + 1) + f->at;
  char *text = malloc(f->size + 64), *to = text, *const stop = text + f->size;
  if (!text) {
    fputs("huz: out of memory\n", stderr);
    exit(1);
  }
  while (to < stop) {
    const uint8_t both = *p++;
    uint32_t n = packed_count(&p, both >> 4);
    for (uint32_t k = 0; k < n; k += 16) memcpy(to + k, p + k, 16); // up to 15 bytes too many: the next ones go there
    to += n, p += n;
    if (to >= stop) break;
    const char *from = to - (p[0] | (uint32_t)p[1] << 8);
    p += 2;
    n = packed_count(&p, both & 15) + 4;
    if (to - from >= 16)
      for (uint32_t k = 0; k < n; k += 16) memcpy(to + k, from + k, 16);
    else // the copy reads what it writes: a run of something short
      for (uint32_t k = 0; k < n; k++) to[k] = from[k];
    to += n;
  }
  memset(stop, 0, 64);
  return text;
}
