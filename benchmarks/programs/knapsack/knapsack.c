#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define ITEMS 2000
#define ROOM 100000

int main(void) {
  int64_t *best = calloc(ROOM + 1, sizeof *best);
  uint64_t x = 42;
  for (int i = 0; i < ITEMS; i++) {
    x = x * 6364136223846793005u + 1442695040888963407u;
    int64_t weight = (int64_t)((x >> 33) % 1000) + 1, value = (int64_t)((x >> 45) % 10000) + weight;
    for (int64_t w = ROOM; w >= weight; w--) {
      int64_t with = best[w - weight] + value;
      if (with > best[w]) best[w] = with;
    }
  }
  int64_t sum = 0;
  for (int64_t w = 0; w <= ROOM; w++) sum += best[w];
  printf("knapsack %d x %d: best %lld sum %lld\n", ITEMS, ROOM, (long long)best[ROOM], (long long)sum);
}
