// In-place quicksort of u64 values from a 64-bit LCG: middle pivot, Hoare partition over a
// half-open range, recursion into the smaller side and a loop over the larger one.
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef N
#define N 3000000
#endif

static void quicksort(uint64_t *a, uint64_t lo, uint64_t hi) {
  while (hi - lo > 1) {
    const uint64_t pivot = a[lo + (hi - lo) / 2];
    uint64_t i = lo, j = hi;
    for (;;) {
      while (a[i] < pivot) i++;
      j--;
      while (pivot < a[j]) j--;
      if (i >= j) break;
      const uint64_t t = a[i];
      a[i] = a[j];
      a[j] = t;
      i++;
    }
    // Now a[lo..i] <= pivot <= a[i..hi], and neither side is empty.
    if (i - lo < hi - i) {
      quicksort(a, lo, i);
      lo = i;
    } else {
      quicksort(a, i, hi);
      hi = i;
    }
  }
}

int main(void) {
  const uint64_t n = N;
  uint64_t *a = malloc(n * sizeof(uint64_t));
  if (!a) return 1;
  uint64_t x = 42;
  for (uint64_t i = 0; i < n; i++) {
    x = x * 6364136223846793005u + 1442695040888963407u;
    a[i] = x;
  }
  quicksort(a, 0, n);
  uint64_t misplaced = 0, hash = 14695981039346656037u;
  for (uint64_t i = 0; i < n; i++) {
    if (i > 0 && a[i - 1] > a[i]) misplaced++;
    hash = (hash ^ a[i]) * 1099511628211u;
  }
  printf("quicksort %" PRIu64 ": misplaced %" PRIu64 " hash %" PRIu64 "\n", n, misplaced, hash);
  free(a);
  return 0;
}
