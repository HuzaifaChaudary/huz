// Mandelbrot: sum of the escape iterations of every point of a W x H grid over
// [-2.0, 0.5] x [-1.25, 1.25], at most MAX_ITER per point, in f64.
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>

#ifndef W
#define W 1500
#endif
#ifndef H
#define H 1500
#endif
#ifndef MAX_ITER
#define MAX_ITER 200
#endif

static uint64_t escape(double cr, double ci) {
  double zr = 0.0, zi = 0.0;
  uint64_t n = 0;
  while (n < MAX_ITER) {
    const double zr2 = zr * zr;
    const double zi2 = zi * zi;
    if (zr2 + zi2 > 4.0) break;
    zi = 2.0 * zr * zi + ci;
    zr = zr2 - zi2 + cr;
    n++;
  }
  return n;
}

int main(void) {
  uint64_t total = 0;
  for (uint64_t y = 0; y < H; y++) {
    const double ci = (double)y * 2.5 / (double)H - 1.25;
    for (uint64_t x = 0; x < W; x++) {
      const double cr = (double)x * 2.5 / (double)W - 2.0;
      total += escape(cr, ci);
    }
  }
  printf("mandelbrot %dx%d: %" PRIu64 "\n", W, H, total);
  return 0;
}
