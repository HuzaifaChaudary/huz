#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SIDE 1200
#define STEPS 200

static void step(const double *restrict a, double *restrict b, int64_t n) {
  for (int64_t i = 1; i < n - 1; i++)
    for (int64_t j = 1; j < n - 1; j++)
      b[i * n + j] = 0.25 * (a[(i - 1) * n + j] + a[(i + 1) * n + j] + a[i * n + j - 1] + a[i * n + j + 1]);
}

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
