// Sieve of Eratosthenes: one byte per number 0..=N, 0 = prime so far, 1 = composite.
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef N
#define N 50000000
#endif

int main(void) {
  const uint64_t n = N;
  uint8_t *composite = calloc(n + 1, 1);
  if (!composite) return 1;
  for (uint64_t i = 2; i * i <= n; i++) {
    if (composite[i] == 0) {
      for (uint64_t j = i * i; j <= n; j += i) composite[j] = 1;
    }
  }
  uint64_t count = 0, sum = 0;
  for (uint64_t i = 2; i <= n; i++) {
    if (composite[i] == 0) {
      count += 1;
      sum += i;
    }
  }
  printf("primes <= %" PRIu64 ": count %" PRIu64 " sum %" PRIu64 "\n", n, count, sum);
  free(composite);
  return 0;
}
