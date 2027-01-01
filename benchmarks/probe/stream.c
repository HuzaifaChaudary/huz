// A probe: does it pay to write a large list past the caches? The heat plate of benchmarks/programs/jacobi.
// MODE 0: the plain loop. MODE 1: four numbers a round by hand. MODE 2: the same with stores past the caches.
#include <immintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef SIDE
#define SIDE 1200
#define STEPS 200
#endif

#if MODE == 0
static void step(const double *restrict a, double *restrict b, int64_t n) {
  for (int64_t i = 1; i < n - 1; i++)
    for (int64_t j = 1; j < n - 1; j++)
      b[i * n + j] = 0.25 * (a[(i - 1) * n + j] + a[(i + 1) * n + j] + a[i * n + j - 1] + a[i * n + j + 1]);
}
#else
__attribute__((target("avx2"))) static void step(const double *restrict a, double *restrict b, int64_t n) {
  const __m256d quarter = _mm256_set1_pd(0.25);
  for (int64_t i = 1; i < n - 1; i++) {
    const double *up = a + (i - 1) * n, *mid = a + i * n, *down = a + (i + 1) * n;
    double *to = b + i * n;
    int64_t j = 1;
    for (; j < n - 1 && ((uintptr_t)(to + j) & 31); j++) to[j] = 0.25 * (up[j] + down[j] + mid[j - 1] + mid[j + 1]);
    for (; j + 4 <= n - 1; j += 4) {
      __m256d s = _mm256_add_pd(_mm256_loadu_pd(up + j), _mm256_loadu_pd(down + j));
      s = _mm256_add_pd(_mm256_add_pd(s, _mm256_loadu_pd(mid + j - 1)), _mm256_loadu_pd(mid + j + 1));
#if MODE == 1
      _mm256_store_pd(to + j, _mm256_mul_pd(quarter, s));
#else
      _mm256_stream_pd(to + j, _mm256_mul_pd(quarter, s));
#endif
    }
    for (; j < n - 1; j++) to[j] = 0.25 * (up[j] + down[j] + mid[j - 1] + mid[j + 1]);
  }
#if MODE == 2
  _mm_sfence();
#endif
}
#endif

int main(void) {
  double *a = calloc(SIDE * SIDE, sizeof *a), *b = malloc(SIDE * SIDE * sizeof *b), sum = 0;
  for (int j = 0; j < SIDE; j++) a[j] = 100, a[j * SIDE] = j % 50;
  memcpy(b, a, SIDE * SIDE * sizeof *b);
  for (int s = 0; s < STEPS; s++) {
    step(a, b, SIDE);
    double *t = a;
    a = b, b = t;
  }
  for (int i = 0; i < SIDE * SIDE; i++) sum += a[i];
  printf("jacobi %d x %d: sum %.3f middle %.9f\n", SIDE, STEPS, sum, a[SIDE * 30 + 30]);
}
