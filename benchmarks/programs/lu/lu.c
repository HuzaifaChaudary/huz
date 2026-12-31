#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define N 900

static void swap(double *a, double *b) {
  double t = *a;
  *a = *b, *b = t;
}

static void solve(double *restrict a, double *restrict b, int64_t n) {
  for (int64_t k = 0; k < n; k++) {
    int64_t p = k;
    for (int64_t i = k + 1; i < n; i++)
      if (fabs(a[i * n + k]) > fabs(a[p * n + k])) p = i;
    if (p != k) {
      for (int64_t j = 0; j < n; j++) swap(&a[k * n + j], &a[p * n + j]);
      swap(&b[k], &b[p]);
    }
    for (int64_t i = k + 1; i < n; i++) {
      double f = a[i * n + k] / a[k * n + k];
      a[i * n + k] = f;
      for (int64_t j = k + 1; j < n; j++) a[i * n + j] = a[i * n + j] - f * a[k * n + j];
      b[i] = b[i] - f * b[k];
    }
  }
  for (int64_t i = n; i-- > 0;) {
    double s = b[i];
    for (int64_t j = i + 1; j < n; j++) s = s - a[i * n + j] * b[j];
    b[i] = s / a[i * n + i];
  }
}

int main(void) {
  double *a = calloc(N * N, sizeof *a), *b = calloc(N, sizeof *b);
  uint64_t x = 42;
  for (int i = 0; i < N; i++)
    for (int j = 0; j < N; j++) {
      x = x * 6364136223846793005u + 1442695040888963407u;
      a[i * N + j] = (double)(x >> 40) / 16777216.0 - 0.5;
      b[i] += a[i * N + j] * (double)(j % 7 + 1);
    }
  solve(a, b, N);
  double worst = 0;
  for (int i = 0; i < N; i++) worst = fmax(worst, fabs(b[i] - (double)(i % 7 + 1)));
  printf("lu %d: first %.4f last %.4f close %s\n", N, b[0], b[N - 1], worst < 0.000001 ? "true" : "false");
}
