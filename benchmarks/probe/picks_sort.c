// Heapsort of COUNT numbers, ROUNDS times: the same steps as picks_sort.huz.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#ifndef COUNT
#define COUNT 50000
#define ROUNDS 40
#define KIND 0
#endif

static uint64_t lcg(uint64_t x) { return x * 6364136223846793005ull + 1442695040888963407ull; }

static void sink(int64_t *heap, int64_t from, int64_t count) {
  int64_t v = heap[from], i = from;
  for (;;) {
    int64_t down = 2 * i + 1;
    if (down >= count) break;
    if (down + 1 < count && heap[down + 1] > heap[down]) down++;
    if (heap[down] <= v) break;
    heap[i] = heap[down];
    i = down;
  }
  heap[i] = v;
}

static void sort(int64_t *a, int64_t n) {
  for (int64_t from = n / 2 - 1; from >= 0; from--) sink(a, from, n);
  for (int64_t last = n - 1; last >= 1; last--) {
    int64_t t = a[0];
    a[0] = a[last];
    a[last] = t;
    sink(a, 0, last);
  }
}

int main(void) {
  uint64_t x = 42, sum = 0;
  int64_t *a = malloc(COUNT * sizeof *a);
  for (int64_t round = 0; round < ROUNDS; round++) {
    for (int64_t i = 0; i < COUNT; i++) {
      x = lcg(x);
      int64_t r = (int64_t)(x >> 33);
      a[i] = KIND == 0 ? r : KIND == 1 ? 7 : KIND == 2 ? i + round : r % 4;
    }
    sort(a, COUNT);
    sum = sum * 31 + (uint64_t)a[COUNT / 3] + (uint64_t)a[COUNT - 1];
  }
  printf("heapsort %d x %d, kind %d: %lld\n", COUNT, ROUNDS, KIND, (long long)sum);
  return 0;
}
