// The dijkstra benchmark with the heap in local values, as huz has it.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define SIDE 1000
#define CELLS (SIDE * SIDE)

typedef struct { int64_t *v, count, room; } Heap;

static void add(Heap *h, int64_t v) {
  if (h->count == h->room) h->v = realloc(h->v, (size_t)(h->room = h->room * 2 + 64) * sizeof *h->v);
  int64_t i = h->count++;
  while (i > 0) {
    int64_t up = (i - 1) / 2;
    if (h->v[up] <= v) break;
    h->v[i] = h->v[up], i = up;
  }
  h->v[i] = v;
}

static int64_t take(Heap *h) {
  int64_t top = h->v[0], v = h->v[--h->count], i = 0;
  if (!h->count) return top;
  for (;;) {
    int64_t down = 2 * i + 1;
    if (down >= h->count) break;
    if (down + 1 < h->count && h->v[down + 1] < h->v[down]) down++;
    if (h->v[down] >= v) break;
    h->v[i] = h->v[down], i = down;
  }
  h->v[i] = v;
  return top;
}

static void relax(Heap *h, int64_t *dist, const int64_t *cost, int64_t from, int64_t to) {
  int64_t d = dist[from] + cost[to];
  if (d < dist[to]) dist[to] = d, add(h, d << 20 | to);
}

int main(void) {
  int64_t *cost = malloc(CELLS * sizeof *cost), *dist = malloc(CELLS * sizeof *dist);
  uint64_t x = 42;
  for (int64_t i = 0; i < CELLS; i++) {
    x = x * 6364136223846793005u + 1442695040888963407u;
    cost[i] = (int64_t)((x >> 40) % 100) + 1, dist[i] = 1ll << 40;
  }
  dist[0] = 0;
  Heap heap = {0}, *h = &heap;
  add(h, 0);
  int64_t taken = 0, sum = 0;
  while (h->count) {
    int64_t top = take(h), at = top & 0xFFFFF;
    if (top >> 20 > dist[at]) continue;
    taken++;
    if (at % SIDE > 0) relax(h, dist, cost, at, at - 1);
    if (at % SIDE < SIDE - 1) relax(h, dist, cost, at, at + 1);
    if (at >= SIDE) relax(h, dist, cost, at, at - SIDE);
    if (at < CELLS - SIDE) relax(h, dist, cost, at, at + SIDE);
  }
  for (int64_t i = 0; i < CELLS; i++) sum += dist[i];
  printf("dijkstra %d: taken %lld corner %lld sum %lld\n", SIDE, (long long)taken, (long long)dist[CELLS - 1],
         (long long)sum);
}
