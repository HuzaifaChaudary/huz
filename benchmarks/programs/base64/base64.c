#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define N 12000000
#define ROUNDS 4
static const char DIGITS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void encode(const uint8_t *restrict data, uint8_t *restrict text) {
  for (int64_t i = 0; i < N / 3; i++) {
    int64_t v = (int64_t)data[3 * i] << 16 | (int64_t)data[3 * i + 1] << 8 | data[3 * i + 2];
    text[4 * i] = (uint8_t)DIGITS[v >> 18], text[4 * i + 1] = (uint8_t)DIGITS[v >> 12 & 63];
    text[4 * i + 2] = (uint8_t)DIGITS[v >> 6 & 63], text[4 * i + 3] = (uint8_t)DIGITS[v & 63];
  }
}

static void decode(const uint8_t *restrict text, const int64_t *restrict value, uint8_t *restrict data) {
  for (int64_t i = 0; i < N / 3; i++) {
    int64_t v =
        value[text[4 * i]] << 18 | value[text[4 * i + 1]] << 12 | value[text[4 * i + 2]] << 6 | value[text[4 * i + 3]];
    data[3 * i] = (uint8_t)(v >> 16), data[3 * i + 1] = (uint8_t)(v >> 8), data[3 * i + 2] = (uint8_t)v;
  }
}

int main(void) {
  int64_t value[256] = {0}, sum = 0, letters = 0;
  for (int i = 0; i < 64; i++) value[(uint8_t)DIGITS[i]] = i;
  uint8_t *data = malloc(N), *text = malloc(N / 3 * 4), *back = malloc(N);
  uint64_t x = 42;
  for (int i = 0; i < N; i++) x = x * 6364136223846793005u + 1442695040888963407u, data[i] = (uint8_t)(x >> 50);
  for (int round = 0; round < ROUNDS; round++) {
    data[round] = (uint8_t)round;
    encode(data, text);
    decode(text, value, back);
    sum += text[round * 1001] + back[round * 7];
  }
  for (int i = 0; i < N / 3 * 4; i++) letters += text[i];
  printf("base64 %d: same %s letters %lld sum %lld\n", N, memcmp(back, data, N) ? "false" : "true", (long long)letters,
         (long long)sum);
}
