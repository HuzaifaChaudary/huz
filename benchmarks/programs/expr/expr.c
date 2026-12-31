#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define SIZE 6000000
#define ROUNDS 4

static char *text;
static int64_t len, room;
static uint64_t x = 42;

static void push(char c) {
  if (len == room) text = realloc(text, (size_t)(room = room * 2 + 64));
  text[len++] = c;
}

static void formula(int depth) {
  x = x * 6364136223846793005u + 1442695040888963407u;
  if (depth == 0 || x >> 60 < 3) {
    char d[8];
    int n = 0;
    uint64_t v = (x >> 40) % 10000;
    do d[n++] = (char)('0' + v % 10);
    while (v /= 10);
    while (n) push(d[--n]);
    return;
  }
  if ((x >> 56) % 4 == 0) {
    push('('), formula(depth - 1), push(')');
    return;
  }
  char op = "+-*"[(x >> 50) % 3];
  formula(depth - 1), push(op), formula(depth - 1);
}

static uint64_t sum(const char *s, int64_t *at);

static uint64_t atom(const char *s, int64_t *at) {
  if (s[*at] == '(') {
    ++*at;
    uint64_t v = sum(s, at);
    ++*at;
    return v;
  }
  uint64_t v = 0;
  while (*at < len && s[*at] >= '0' && s[*at] <= '9') v = v * 10 + (uint64_t)(s[(*at)++] - '0');
  return v;
}

static uint64_t product(const char *s, int64_t *at) {
  uint64_t v = atom(s, at);
  while (*at < len && s[*at] == '*') ++*at, v *= atom(s, at);
  return v;
}

static uint64_t sum(const char *s, int64_t *at) {
  uint64_t v = product(s, at);
  while (*at < len) {
    char c = s[*at];
    if (c == '+')
      ++*at, v += product(s, at);
    else if (c == '-')
      ++*at, v -= product(s, at);
    else
      break;
  }
  return v;
}

int main(void) {
  push('1');
  while (len < SIZE) push('+'), formula(12);
  uint64_t total = 0;
  for (int i = 0; i < ROUNDS; i++) {
    int64_t at = 0;
    total += sum(text, &at);
  }
  printf("expr %lld: %lld\n", (long long)len, (long long)total);
}
