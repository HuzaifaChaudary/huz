#include <stdint.h>
#include <stdio.h>
#define N 14
#define ALL ((1u << N) - 1)

static int64_t place(uint32_t cols, uint32_t left, uint32_t right) {
  if (cols == ALL) return 1;
  int64_t n = 0;
  uint32_t free = ALL & ~(cols | left | right);
  while (free) {
    uint32_t bit = free & (~free + 1);
    free ^= bit;
    n += place(cols | bit, (left | bit) << 1, (right | bit) >> 1);
  }
  return n;
}

int main(void) { printf("queens %d: %lld\n", N, (long long)place(0, 0, 0)); }
