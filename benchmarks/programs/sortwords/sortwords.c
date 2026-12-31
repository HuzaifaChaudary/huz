#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define N 600000

static int compare(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

int main(void) {
  char **words = malloc(N * sizeof *words);
  uint64_t x = 42;
  for (int i = 0; i < N; i++) {
    x = x * 6364136223846793005u + 1442695040888963407u;
    uint64_t n = 3 + (x >> 40) % 12, h = x >> 8;
    words[i] = malloc(n + 1);
    for (uint64_t k = 0; k < n; k++) words[i][k] = (char)('a' + h % 13), h = h / 13 + 5;
    words[i][n] = 0;
  }
  qsort(words, N, sizeof *words, compare);
  int64_t different = 1;
  uint64_t hash = 14695981039346656037u;
  for (int i = 0; i < N; i++) {
    if (i && strcmp(words[i], words[i - 1])) different++;
    uint64_t n = strlen(words[i]);
    hash = (hash ^ n ^ (uint8_t)words[i][n / 2]) * 1099511628211u;
  }
  printf("sortwords %d: first %s last %s different %lld hash %llu\n", N, words[0], words[N - 1], (long long)different,
         (unsigned long long)hash);
}
