// Spectral norm of the infinite matrix A[i][j] = 1 / ((i+j)(i+j+1)/2 + i + 1), cut to N x N,
// by 10 rounds of the power method on A^T A. A[i][j] * v[j] is computed as one division,
// v[j] / denominator(i, j), so there is no product that fused multiply-add could absorb.
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef N
#define N 2400
#endif

static inline double denominator(uint64_t i, uint64_t j) { return (double)((i + j) * (i + j + 1) / 2 + i + 1); }

static void mul_av(const double *v, double *out) {
  for (uint64_t i = 0; i < N; i++) {
    double sum = 0.0;
    for (uint64_t j = 0; j < N; j++) sum += v[j] / denominator(i, j);
    out[i] = sum;
  }
}

static void mul_atv(const double *v, double *out) {
  for (uint64_t i = 0; i < N; i++) {
    double sum = 0.0;
    for (uint64_t j = 0; j < N; j++) sum += v[j] / denominator(j, i);
    out[i] = sum;
  }
}

int main(void) {
  double *u = malloc(N * sizeof(double));
  double *v = malloc(N * sizeof(double));
  double *t = malloc(N * sizeof(double));
  if (!u || !v || !t) return 1;
  for (uint64_t i = 0; i < N; i++) u[i] = 1.0;
  for (int r = 0; r < 10; r++) {
    mul_av(u, t);
    mul_atv(t, v);
    mul_av(v, t);
    mul_atv(t, u);
  }
  double vbv = 0.0, vv = 0.0;
  for (uint64_t i = 0; i < N; i++) {
    vbv += u[i] * v[i];
    vv += v[i] * v[i];
  }
  printf("%.9f\n", sqrt(vbv / vv));
  free(u);
  free(v);
  free(t);
  return 0;
}
