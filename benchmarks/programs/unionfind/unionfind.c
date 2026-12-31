#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define N 3000000

static uint32_t root(uint32_t *parent, uint32_t i) {
  while (parent[i] != i) parent[i] = parent[parent[i]], i = parent[i];
  return i;
}

int main(void) {
  uint32_t *parent = malloc(N * sizeof *parent), *size = malloc(N * sizeof *size), largest = 0;
  for (uint32_t i = 0; i < N; i++) parent[i] = i, size[i] = 1;
  int64_t groups = N;
  uint64_t x = 42;
  for (int i = 0; i < N; i++) {
    x = x * 6364136223846793005u + 1442695040888963407u;
    uint32_t a = root(parent, (uint32_t)((x >> 32) % N));
    x = x * 6364136223846793005u + 1442695040888963407u;
    uint32_t b = root(parent, (uint32_t)((x >> 32) % N));
    if (a == b) continue;
    if (size[a] < size[b]) {
      uint32_t t = a;
      a = b, b = t;
    }
    parent[b] = a, size[a] += size[b], groups--;
  }
  for (int i = 0; i < N; i++)
    if (size[i] > largest) largest = size[i];
  printf("unionfind %d: groups %lld largest %u\n", N, (long long)groups, largest);
}
