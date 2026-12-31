// Used by many.py: compares the results of many.huz, read from the standard input, with those of the C library.
// many FUNCTION SEED COUNT FAR prints the arguments and the result, as bits, where the two are more than FAR floats apart.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint64_t u64;

static u64 next(u64 *state) { // splitmix64
  u64 z = *state += 0x9e3779b97f4a7c15;
  z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9;
  z = (z ^ z >> 27) * 0x94d049bb133111eb;
  return z ^ z >> 31;
}

static double number(u64 r, u64 usual) {
  double d;
  if (r & 1024) r = (r & 0x800fffffffffffff) | (usual + (r >> 11 & 15)) << 52;
  memcpy(&d, &r, 8);
  return d;
}

static u64 bits(double d) {
  u64 b;
  memcpy(&b, &d, 8);
  return b;
}

static int64_t place(double d) { // neighbouring floats have neighbouring places
  int64_t b = (int64_t)bits(d);
  return b < 0 ? INT64_MIN - b : b;
}

int main(int argc, char **argv) {
  if (argc != 5) return 2;
  const char *f = argv[1];
  u64 state = strtoull(argv[2], NULL, 10), count = strtoull(argv[3], NULL, 10), far = strtoull(argv[4], NULL, 10);
  u64 usual = strcmp(f, "exp") ? 1013 : 1017, same = 0, seen = 0;
  static char line[64];
  for (; seen < count && fgets(line, sizeof line, stdin); seen++) {
    double x = number(next(&state), usual), y = number(next(&state), usual), want, got;
    u64 b = 0;
    for (const char *p = line; *p >= '0'; p++) b = b * 10 + (u64)(*p - '0');
    memcpy(&got, &b, 8);
    if (!strcmp(f, "sin"))
      want = sin(x);
    else if (!strcmp(f, "cos"))
      want = cos(x);
    else if (!strcmp(f, "tan"))
      want = tan(x);
    else if (!strcmp(f, "exp"))
      want = exp(x);
    else if (!strcmp(f, "log"))
      want = log(x);
    else if (!strcmp(f, "pow"))
      want = pow(x, y);
    else if (!strcmp(f, "atan2"))
      want = atan2(x, y);
    else
      want = fmod(x, y);
    if (bits(got) == bits(want) || (isnan(got) && isnan(want))) {
      same++;
      continue;
    }
    u64 apart =
        isnan(got) || isnan(want) || signbit(got) != signbit(want) ? UINT64_MAX : (u64)llabs(place(got) - place(want));
    if (apart > far) printf("%llu %llu %llu\n", bits(x), bits(y), b);
  }
  printf("seen %llu same %llu\n", seen, same);
}
