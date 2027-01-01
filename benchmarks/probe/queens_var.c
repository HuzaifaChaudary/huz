// Shapes of the queens search, to see which one each processor likes. -DV=...
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define N 14
#define ALL ((1u << N) - 1)
#define ADD(n, x)                                                                                                      \
  do {                                                                                                                 \
    if (__builtin_add_overflow(n, x, &n)) abort();                                                                     \
  } while (0)

#if V == 0 // as benchmarks/programs/queens/queens.c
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
#elif V == 1 // the same with a checked sum
static int64_t place(uint32_t cols, uint32_t left, uint32_t right) {
  if (cols == ALL) return 1;
  int64_t n = 0;
  uint32_t free = ALL & ~(cols | left | right);
  while (free) {
    uint32_t bit = free & (~free + 1);
    free ^= bit;
    ADD(n, place(cols | bit, (left | bit) << 1, (right | bit) >> 1));
  }
  return n;
}
#else // the caller tests whether the call would return at once
static int64_t rest(uint32_t cols, uint32_t left, uint32_t right, uint32_t free) {
  int64_t n = 0;
  do {
    uint32_t bit = free & (~free + 1);
    free ^= bit;
    uint32_t c = cols | bit, l = (left | bit) << 1, r = (right | bit) >> 1, f = ALL & ~(c | l | r);
#if V == 2 // both results go through the checked sum
    int64_t got;
    if (c == ALL) got = 1;
    else if (!f) got = 0;
    else got = rest(c, l, r, f);
    ADD(n, got);
#elif V == 3 // nothing is added for 0
    if (c == ALL) ADD(n, 1);
    else if (f) ADD(n, rest(c, l, r, f));
#elif V == 4 // and the common test comes first
    if (f) ADD(n, rest(c, l, r, f));
    else if (c == ALL) ADD(n, 1);
#elif V == 5 // as 4, sums not checked
    if (f) n += rest(c, l, r, f);
    else if (c == ALL) n += 1;
#elif V == 6 // as 4, without a jump for the full board
    if (f) ADD(n, rest(c, l, r, f));
    else ADD(n, c == ALL);
#endif
  } while (free);
  return n;
}
static int64_t place(uint32_t cols, uint32_t left, uint32_t right) {
  if (cols == ALL) return 1;
  uint32_t free = ALL & ~(cols | left | right);
  return free ? rest(cols, left, right, free) : 0;
}
#endif

int main(void) { printf("queens %d: %lld\n", N, (long long)place(0, 0, 0)); }
