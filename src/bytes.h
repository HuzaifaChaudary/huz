// bytes.h - an array of bytes that grows, and numbers written into it, the lowest byte first.
#pragma once
#include "mem.h"
#include "os.h"

static inline void bytes_room(Bytes *b, size_t need) {
  if (b->cap - b->n >= need) return;
  b->cap = b->cap * 2 > b->n + need ? b->cap * 2 : b->n + need;
  b->p = xrealloc(b->p, b->cap);
}

static inline void bytes_add(Bytes *b, const void *p, size_t n) {
  bytes_room(b, n);
  if (n) memcpy(b->p + b->n, p, n);
  b->n += n;
}

static inline void put2(Bytes *b, uint16_t v) { bytes_add(b, &v, 2); }

static inline void put4(Bytes *b, uint32_t v) { bytes_add(b, &v, 4); }

static inline void put8(Bytes *b, uint64_t v) { bytes_add(b, &v, 8); }

// A text in a field of n bytes, filled up with zeros.
static inline void put_field(Bytes *b, const char *text, size_t n) {
  const size_t len = strlen(text);
  bytes_add(b, text, len < n ? len : n);
  for (size_t i = len; i < n; i++) bytes_add(b, "", 1);
}

static inline void put_zeros_to(Bytes *b, size_t n) { // up to n bytes in all
  while (b->n < n) bytes_add(b, "", 1);
}
