// Base64 of N bytes, ROUNDS times: the plain loop against three loops on vectors from encx.ll.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define N 12000000
#define ROUNDS 4
static const char DIGITS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
void encode_ssse3(const uint8_t *restrict data, uint8_t *restrict text, int64_t groups);
void encode_avx2(const uint8_t *restrict data, uint8_t *restrict text, int64_t groups);
void encode_vbmi(const uint8_t *restrict data, uint8_t *restrict text, int64_t groups);
static double now(void) {
  struct timespec t;
  timespec_get(&t, TIME_UTC);
  return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}
__attribute__((noinline)) static void plain(const uint8_t *restrict data, uint8_t *restrict text, int64_t from, int64_t to) {
  for (int64_t i = from; i < to; i++) {
    int64_t v = (int64_t)data[3 * i] << 16 | (int64_t)data[3 * i + 1] << 8 | data[3 * i + 2];
    text[4 * i] = (uint8_t)DIGITS[v >> 18], text[4 * i + 1] = (uint8_t)DIGITS[v >> 12 & 63];
    text[4 * i + 2] = (uint8_t)DIGITS[v >> 6 & 63], text[4 * i + 3] = (uint8_t)DIGITS[v & 63];
  }
}
int main(void) {
  uint8_t *data = malloc(N), *text = malloc(N / 3 * 4), *want = malloc(N / 3 * 4);
  uint64_t x = 42;
  for (int i = 0; i < N; i++) x = x * 6364136223846793005u + 1442695040888963407u, data[i] = (uint8_t)(x >> 50);
  plain(data, want, 0, N / 3);
  __builtin_cpu_init();
  const int have[4] = {1, __builtin_cpu_supports("ssse3"), __builtin_cpu_supports("avx2"), __builtin_cpu_supports("avx512vbmi")};
  static const char *const NAME[4] = {"plain", "ssse3", "avx2", "vbmi"};
  static const int LANES[4] = {1, 16, 32, 64};
  for (int way = 0; way < 4; way++) {
    if (!have[way]) continue;
    double best = 1e9;
    for (int r = 0; r < 7; r++) {
      memset(text, 0, N / 3 * 4);
      double t = now();
      for (int k = 0; k < ROUNDS; k++) {
        if (way == 1) encode_ssse3(data, text, N / 3);
        if (way == 2) encode_avx2(data, text, N / 3);
        if (way == 3) encode_vbmi(data, text, N / 3);
        plain(data, text, way ? N / 3 & -LANES[way] : 0, N / 3);
      }
      t = now() - t;
      if (t < best) best = t;
    }
    printf("RESULT encode %s %.1f ms %s\n", NAME[way], best, memcmp(text, want, N / 3 * 4) ? "WRONG" : "ok");
  }
  return 0;
}
