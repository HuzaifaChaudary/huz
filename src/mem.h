// mem.h - memory, or the end of the compiler.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline void *xrealloc(void *p, size_t n) {
  p = realloc(p, n ? n : 1);
  if (!p) {
    fputs("huz: out of memory\n", stderr);
    exit(1);
  }
  return p;
}

static inline void *xzalloc(size_t n) { return memset(xrealloc(NULL, n), 0, n); }

static inline uint64_t hash_bytes(const void *p, size_t n) {
  uint64_t h = 14695981039346656037ull;
  for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 1099511628211ull;
  return h ^ h >> 32;
}
