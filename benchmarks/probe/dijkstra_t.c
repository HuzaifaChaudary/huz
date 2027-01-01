// The dijkstra benchmark, with the time of its three parts in microseconds.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static long long now(void) {
  struct timespec t;
  timespec_get(&t, TIME_UTC);
  return t.tv_sec * 1000000ll + t.tv_nsec / 1000;
}
#define SIDE 1000
#define CELLS (SIDE * SIDE)

static int64_t *heap, count, room;

static void add(int64_t v) {
  if (count == room) heap = realloc(heap, (size_t)(room = room * 2 + 64) * sizeof *heap);
  int64_t i = count++;
  while (i > 0) {
    int64_t up = (i - 1) / 2;
    if (heap[up] <= v) break;
    heap[i] = heap[up], i = up;
  }
  heap[i] = v;
}

static int64_t take(void) {
  int64_t top = heap[0], v = heap[--count], i = 0;
  if (!count) return top;
  for (;;) {
    int64_t down = 2 * i + 1;
    if (down >= count) break;
    if (down + 1 < count && heap[down + 1] < heap[down]) down++;
    if (heap[down] >= v) break;
    heap[i] = heap[down], i = down;
  }
  heap[i] = v;
  return top;
}

static void relax(int64_t *dist, const int64_t *cost, int64_t from, int64_t to) {
  int64_t d = dist[from] + cost[to];
  if (d < dist[to]) dist[to] = d, add(d << 20 | to);
}

int main(void) {
  long long t0 = now();
  int64_t *cost = malloc(CELLS * sizeof *cost), *dist = malloc(CELLS * sizeof *dist);
  uint64_t x = 42;
  for (int64_t i = 0; i < CELLS; i++) {
    x = x * 6364136223846793005u + 1442695040888963407u;
    cost[i] = (int64_t)((x >> 40) % 100) + 1, dist[i] = 1ll << 40;
  }
  dist[0] = 0;
  add(0);
  int64_t taken = 0, sum = 0;
  long long t1 = now();
  while (count) {
    int64_t top = take(), at = top & 0xFFFFF;
    if (top >> 20 > dist[at]) continue;
    taken++;
    if (at % SIDE > 0) relax(dist, cost, at, at - 1);
    if (at % SIDE < SIDE - 1) relax(dist, cost, at, at + 1);
    if (at >= SIDE) relax(dist, cost, at, at - SIDE);
    if (at < CELLS - SIDE) relax(dist, cost, at, at + SIDE);
  }
  long long t2 = now();
  for (int64_t i = 0; i < CELLS; i++) sum += dist[i];
  long long t3 = now();
  printf("parts %lld %lld %lld\n", t1 - t0, t2 - t1, t3 - t2);
  printf("dijkstra %d: taken %lld corner %lld sum %lld\n", SIDE, (long long)taken, (long long)dist[CELLS - 1],
         (long long)sum);
}
