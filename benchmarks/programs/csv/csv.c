#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define LINES 1500000
#define CITIES 800
#define SLOTS 4096

typedef struct {
  const char *name;
  int64_t len, count, cents;
} City;

static City table[SLOTS];

static City *find(const char *s, int64_t n) {
  uint64_t h = 14695981039346656037u;
  for (int64_t i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 1099511628211u;
  for (uint64_t at = h >> 52;; at = (at + 1) % SLOTS) {
    City *c = &table[at];
    if (!c->name) return c->name = s, c->len = n, c;
    if (c->len == n && !memcmp(c->name, s, (size_t)n)) return c;
  }
}

static char *number(char *p, uint64_t v) {
  char d[20];
  int n = 0;
  do d[n++] = (char)('0' + v % 10);
  while (v /= 10);
  while (n) *p++ = d[--n];
  return p;
}

int main(void) {
  char (*names)[16] = calloc(CITIES, sizeof *names), *text = malloc(LINES * 32), *p = text;
  for (int i = 0; i < CITIES; i++) snprintf(names[i], sizeof *names, "city %d", i * 7919 % 100003);
  uint64_t x = 42;
  for (int i = 0; i < LINES; i++) {
    x = x * 6364136223846793005u + 1442695040888963407u;
    const char *name = names[(x >> 40) % CITIES];
    size_t n = strlen(name);
    p = number(p, (uint64_t)i), *p++ = ',';
    memcpy(p, name, n), p += n, *p++ = ',';
    p = number(p, (x >> 20) % 100000), *p++ = '\n';
  }
  for (char *line = text; line < p;) {
    char *end = memchr(line, '\n', (size_t)(p - line)), *a = memchr(line, ',', (size_t)(end - line)) + 1;
    char *b = memchr(a, ',', (size_t)(end - a));
    int64_t amount = 0;
    for (char *d = b + 1; d < end; d++) amount = amount * 10 + (*d - '0');
    City *c = find(a, b - a);
    c->count++, c->cents += amount;
    line = end + 1;
  }
  int64_t most = 0, count = 0;
  uint64_t sum = 0;
  for (int i = 0; i < SLOTS; i++) {
    City *c = &table[i];
    if (!c->name) continue;
    count++;
    if (c->cents > most) most = c->cents;
    sum += (uint64_t)c->cents * (uint64_t)c->count * (uint64_t)c->len;
  }
  printf("csv %d: bytes %lld cities %lld most %lld sum %lld\n", LINES, (long long)(p - text), (long long)count,
         (long long)most, (long long)sum);
}
