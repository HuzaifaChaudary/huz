// Build one large string from text pieces and decimal integers, then hash its bytes with FNV-1a.
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef N
#define N 3000000
#endif

typedef struct {
  uint8_t *data;
  size_t len, cap;
} Text;

static void reserve(Text *t, size_t spare) {
  if (t->cap - t->len >= spare) return;
  size_t cap = t->cap ? t->cap * 2 : 64;
  while (cap - t->len < spare) cap *= 2;
  t->data = realloc(t->data, cap);
  if (!t->data) abort();
  t->cap = cap;
}

static inline void push(Text *t, const char *s, size_t n) {
  reserve(t, n);
  memcpy(t->data + t->len, s, n);
  t->len += n;
}

#define PUSH(t, literal) push(t, literal, sizeof(literal) - 1)

static const char PAIRS[] = "00010203040506070809101112131415161718192021222324252627282930313233343536373839"
                            "40414243444546474849505152535455565758596061626364656667686970717273747576777879"
                            "8081828384858687888990919293949596979899";

static void push_u64(Text *t, uint64_t x) {
  char digits[20];
  size_t at = 20;
  while (x >= 100) {
    at -= 2;
    memcpy(digits + at, PAIRS + x % 100 * 2, 2);
    x /= 100;
  }
  if (x >= 10) {
    at -= 2;
    memcpy(digits + at, PAIRS + x * 2, 2);
  } else {
    digits[--at] = (char)('0' + x);
  }
  push(t, digits + at, 20 - at);
}

int main(void) {
  Text t = {0};
  reserve(&t, N * 26); // a record is 25.5 bytes on average
  uint64_t x = 42;
  for (uint64_t i = 0; i < N; i++) {
    x = x * 6364136223846793005u + 1442695040888963407u;
    PUSH(&t, "id=");
    push_u64(&t, i);
    PUSH(&t, ",x=");
    push_u64(&t, x >> 44);
    PUSH(&t, ",y=");
    push_u64(&t, x >> 20 & 1023);
    PUSH(&t, "\n");
  }
  uint64_t hash = 14695981039346656037u;
  for (size_t i = 0; i < t.len; i++) hash = (hash ^ t.data[i]) * 1099511628211u;
  printf("strbuild %d: bytes %zu hash %" PRIu64 "\n", N, t.len, hash);
  free(t.data);
  return 0;
}
