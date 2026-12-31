// Compares the runtime's number text with the C library: numbers.c SEED COUNT
// Fixed digits against snprintf, long texts against strtod, and the texts of numbers in the middle between two floats,
// which are the hardest.
#include "../../src/rt.h"
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint64_t u64;

static u64 state, checks, failures;

static u64 rnd(void) { // splitmix64
  u64 z = state += 0x9e3779b97f4a7c15ull;
  z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ z >> 27) * 0x94d049bb133111ebull;
  return z ^ z >> 31;
}

static u64 below(u64 n) { return rnd() % n; }

static double of_bits(u64 b) {
  double d;
  memcpy(&d, &b, 8);
  return d;
}

static u64 bits_of(double d) {
  u64 b;
  memcpy(&b, &d, 8);
  return b;
}

static void failed(const char *what, const char *got, const char *want) {
  if (failures++ < 10) printf("%s\n  got  %s\n  want %s\n", what, got, want);
}

static void print(double v, int digits) {
  char got[400], want[400], what[80];
  memset(got, '#', sizeof got);
  int64_t n = huz_fmt_fix(got, v, digits);
  bool over = got[360] != '#';
  got[n] = 0;
  snprintf(want, sizeof want, "%.*f", digits, v);
  if (isnan(v)) strcpy(want, "nan");
  checks++;
  if (strcmp(got, want) || over) {
    snprintf(what, sizeof what, "%a with %d digits%s", v, digits, over ? ", too much written" : "");
    failed(what, got, want);
  }
}

static void read_text(const char *s, size_t n) { // s[n] is 0
  HuzII r = huz_parse_f64(s, (int64_t)n);
  u64 want = bits_of(strtod(s, NULL));
  checks++;
  if (!r.b || (u64)r.a != want) {
    char a[40], b[40];
    snprintf(a, sizeof a, "%d %a", (int)r.b, of_bits((u64)r.a)), snprintf(b, sizeof b, "1 %a", of_bits(want));
    failed(s, a, b);
  }
}

static double any(void) {
  switch (below(5)) {
  case 0: return of_bits(rnd());                                                    // any exponent
  case 1: return (double)(int64_t)rnd() / (double)(1ull << below(64));              // near 1
  case 2: return (double)below(1000000) / (double)(1ull << below(30));              // often exactly half a digit
  case 3: return of_bits((rnd() & (1ull << 63 | ((1ull << 52) - 1))) >> below(52)); // the smallest ones
  default: return ldexp((double)rnd(), (int)below(960));                            // large whole numbers
  }
}

static void long_text(void) { // random digits, a point and an exponent anywhere
  char s[1100];
  size_t n = 0, digits = 19 + below(below(20) ? 30 : 900), point = below(3) ? below(digits) : digits + 1;
  if (below(2)) s[n++] = '-';
  if (!below(4))
    for (u64 k = below(30); k--;) s[n++] = '0';
  for (size_t i = 0; i < digits; i++) {
    if (i == point) s[n++] = '.';
    s[n++] = (char)('0' + (below(8) ? below(10) : 0));
  }
  if (below(2)) n += (size_t)snprintf(s + n, 20, "e%d", (int)below(700) - 350);
  s[n] = 0;
  read_text(s, n);
}

static void middle(void) { // between two floats, exactly or changed in one late digit
  static char s[1500];
  u64 b = below(3) ? rnd() >> 1 : below(1ull << 53);
  if (below(4) == 0) b = bits_of(ldexp((double)(rnd() >> 11), (int)below(120) - 100)); // of usual size
  if (b >= 0x7fefffffffffffffull) return;
  double lo = of_bits(b), hi = of_bits(b + 1);
  if (lo > 1e300 || lo < 1e-290) return;
  // Digits of (lo + hi) / 2 by schoolbook: the text of lo and the text of the half distance, added.
  static char x[1500], y[1500];
  int nx = snprintf(x, sizeof x, "%.1100f", lo), ny = snprintf(y, sizeof y, "%.1100f", (hi - lo) / 2);
  int carry = 0;
  for (int i = nx - 1, j = ny - 1; i >= 0; i--, j--) {
    if (x[i] == '.') continue;
    int d = x[i] - '0' + carry + (j >= 0 ? y[j] - '0' : 0);
    x[i] = (char)('0' + d % 10), carry = d / 10;
  }
  if (carry) return;
  while (nx > 1 && x[nx - 1] == '0') nx--;
  size_t n = 0;
  if (below(2)) s[n++] = '-';
  memcpy(s + n, x, (size_t)nx), n += (size_t)nx;
  switch (below(4)) {
  case 0: s[n - 1] = (char)(s[n - 1] + (s[n - 1] < '9' && s[n - 1] != '.')); break;
  case 1: s[n - 1] = (char)(s[n - 1] - (s[n - 1] > '0')); break;
  case 2: memcpy(s + n, "0000000001", 10), n += 10; break;
  }
  if (below(3) == 0) n += (size_t)snprintf(s + n, 20, "e%d", 0);
  s[n] = 0;
  read_text(s, n);
}

int main(int argc, char **argv) {
  state = argc > 1 ? strtoull(argv[1], NULL, 10) : 1;
  u64 count = argc > 2 ? strtoull(argv[2], NULL, 10) : 300000;
  static const double EDGE[] = {0.0,
                                -0.0,
                                0.5,
                                1.5,
                                2.5,
                                -0.5,
                                1e15,
                                1e16,
                                1e22,
                                1e23,
                                9.5,
                                99.5,
                                999999999.5,
                                5e-324,
                                2.2250738585072014e-308,
                                1.7976931348623157e308,
                                -1.7976931348623157e308,
                                INFINITY,
                                -INFINITY,
                                NAN,
                                1e-5,
                                0.05,
                                4503599627370496.5,
                                9007199254740993.0,
                                18446744073709551616.0};
  for (size_t i = 0; i < sizeof EDGE / sizeof *EDGE; i++)
    for (int d = 0; d <= 40; d++) print(EDGE[i], d);
  static const char *const TEXT[] = {
      "1797693134862315807937289714053034150799341327100378269361737789804449682927647509466490179775872070963302864166"
      "9288791094655554785194040263065748867150582068190890200070838367627385484581771153176447573027006985557136695962"
      "2842914819860834936475292719074168444365510704342711559699508093042880",
      "1797693134862315807937289714053034150799341327100378269361737789804449682927647509466490179775872070963302864166"
      "9288791094655554785194040263065748867150582068190890200070838367627385484581771153176447573027006985557136695962"
      "2842914819860834936475292719074168444365510704342711559699508093042879.999",
      "0.0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001e400",
      "2.4703282292062327208299439645e-324",
      "2.4703282292062327e-324",
      "2.47032822920623272088284396434110686182e-324",
      "2.47032822920623272088284396434110686183e-324",
      "10000000000000000000000000000000000000000000000000000000e-55",
      "9007199254740993.00000000000000000000000000000000000000000000000000",
      "9007199254740992.99999999999999999999999999999",
      "9007199254740993.00000000000000000000000000000000000000000000000001",
      "00000000000000000000000000000000000000.1",
      "1.00000000000000011102230246251565404236316680908203125",
      "1.00000000000000011102230246251565404236316680908203124",
      "1.00000000000000011102230246251565404236316680908203126",
      "0e99999999999999999999",
      "1e-99999999999999999999"};
  for (size_t i = 0; i < sizeof TEXT / sizeof *TEXT; i++) read_text(TEXT[i], strlen(TEXT[i]));
  { // zeros and an exponent that cancel each other
    static char s[300020];
    s[0] = '1';
    memset(s + 1, '0', 300000);
    strcpy(s + 300001, "e-300000");
    read_text(s, strlen(s));
    s[1] = '.';
    s[300000] = '1';
    strcpy(s + 300001, "e3");
    read_text(s, strlen(s));
  }
  for (u64 i = 0; i < count; i++) {
    double v = any();
    for (int k = 0; k < 3; k++) print(v, (int)below(41));
    long_text();
    if (i % 4 == 0) middle();
  }
  printf("numbers: %llu checks, %llu failed", (unsigned long long)checks, (unsigned long long)failures);
  return failures != 0;
}
