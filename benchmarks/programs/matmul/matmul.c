// c = a * b for N x N f64 matrices in flat row-major arrays, i-k-j loops.
// Every entry is a small whole number, so each sum is exact with or without fused multiply-add.
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef N
#define N 1000
#endif

int main(void) {
  const uint64_t n = N;
  double *a = calloc(n * n, sizeof(double));
  double *b = calloc(n * n, sizeof(double));
  double *c = calloc(n * n, sizeof(double));
  if (!a || !b || !c) return 1;
  for (uint64_t i = 0; i < n; i++) {
    for (uint64_t j = 0; j < n; j++) {
      a[i * n + j] = (double)((i * 3 + j) % 10);
      b[i * n + j] = (double)((i + j * 7) % 10);
    }
  }
  for (uint64_t i = 0; i < n; i++) {
    for (uint64_t k = 0; k < n; k++) {
      const double x = a[i * n + k];
      for (uint64_t j = 0; j < n; j++) c[i * n + j] += x * b[k * n + j];
    }
  }
  double trace = 0.0, sum = 0.0;
  for (uint64_t i = 0; i < n; i++) {
    trace += c[i * n + i];
    for (uint64_t j = 0; j < n; j++) sum += c[i * n + j] * (double)(j % 3 + 1);
  }
  printf("matmul %" PRIu64 ": trace %.1f sum %.1f\n", n, trace, sum);
  free(a);
  free(b);
  free(c);
  return 0;
}
