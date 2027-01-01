// library.c - see library.h
#include "library.h"
#include "embed.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

EMBED(packed_library, HUZ_LIBRARY);

const LibraryFile *library_files(void) { return (const void *)packed_library; }

const LibraryFile *library_find(const char *name, uint32_t len) {
  for (const LibraryFile *f = library_files(); f->name[0]; f++)
    if (len < sizeof f->name && !memcmp(f->name, name, len) && !f->name[len]) return f;
  return NULL;
}

static uint32_t count(const uint8_t **p, uint32_t n) { // see pack.c
  if (n < 15) return n;
  do n += **p;
  while (*(*p)++ == 255);
  return n;
}

char *library_text(const LibraryFile *f) {
  const LibraryFile *end = f;
  while (end->name[0]) end++;
  const uint8_t *p = (const uint8_t *)(end + 1) + f->at;
  char *text = malloc(f->size + 64), *to = text, *const stop = text + f->size;
  if (!text) {
    fputs("huz: out of memory\n", stderr);
    exit(1);
  }
  while (to < stop) {
    const uint8_t both = *p++;
    uint32_t n = count(&p, both >> 4);
    for (uint32_t k = 0; k < n; k += 16) memcpy(to + k, p + k, 16); // up to 15 bytes too many: the next ones go there
    to += n, p += n;
    if (to >= stop) break;
    const char *from = to - (p[0] | (uint32_t)p[1] << 8);
    p += 2;
    n = count(&p, both & 15) + 4;
    if (to - from >= 16)
      for (uint32_t k = 0; k < n; k += 16) memcpy(to + k, from + k, 16);
    else // the copy reads what it writes: a run of something short
      for (uint32_t k = 0; k < n; k++) to[k] = from[k];
    to += n;
  }
  memset(stop, 0, 64);
  return text;
}
