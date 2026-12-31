// rt_num.h - part of rt.c: numbers to text and back.
//
//   whole numbers   8 digits at a time
//   shortest float  Schubfach: R. Giulietti, "The Schubfach way to render doubles"
//   fixed digits    exact, in 128-bit whole numbers
//   text to f64     exact if small, else D. Lemire, "Number parsing at a gigabyte per second"
//
// More than 19 digits on either way are rare and take longer: they need whole numbers of up to 2551 bits.
#include "pow10.h"
typedef unsigned __int128 u128;

static inline uint64_t rd8(const char *p) {
  uint64_t v;
  memcpy(&v, p, 8);
  return v;
}

static const uint64_t TEN[20] = {1ull,
                                 10ull,
                                 100ull,
                                 1000ull,
                                 10000ull,
                                 100000ull,
                                 1000000ull,
                                 10000000ull,
                                 100000000ull,
                                 1000000000ull,
                                 10000000000ull,
                                 100000000000ull,
                                 1000000000000ull,
                                 10000000000000ull,
                                 100000000000000ull,
                                 1000000000000000ull,
                                 10000000000000000ull,
                                 100000000000000000ull,
                                 1000000000000000000ull,
                                 10000000000000000000ull};

// ---------------------------------------------------------------- whole numbers
// The 8 digits of x < 10^8 in one word, the first one in the lowest byte: two halves, 4 pairs, 8 digits.
// Compiled code does the same for small numbers (expr.c, digits8).
static inline uint64_t digits8(uint64_t x) {
  uint64_t h = (x * 3518437209u) >> 45, v = h | (x - h * 10000) << 32; // x / 10000
  uint64_t q = ((v * 10486) >> 20) & 0x7f0000007f;                     // / 100
  v = (v << 16) - q * 6553599;
  q = ((v * 103) >> 10) & 0xf000f000f000f; // / 10
  return (v << 8) - q * 2559;
}

#define ZEROS 0x3030303030303030u

static inline int64_t first_digits(char *p, uint64_t v) { // 1 to 8 of them
  uint64_t w = digits8(v);
  int z = __builtin_ctzll(w | 1ull << 56); // leading zeros fall off
  w = (w | ZEROS) >> (z & 56);
  memcpy(p, &w, 8);
  return 8 - (z >> 3);
}

#ifdef __x86_64__
static inline uint8x16_t digits16(uint64_t v) { // the 16 digits of v < 10^16 as numbers
  uint64_t high = v / TEN[8];
  return (uint8x16_t)(uint64x2_t){digits8(high), digits8(v - high * TEN[8])};
}
#else
// The 16 digits of v < 10^16 as numbers: the same steps with twice as many digits in a vector. A quotient is the
// upper half of twice a product (sqdmulh), and x * 2^16 + q * (1 - 100 * 2^16) puts it in front of the rest.
static inline uint8x16_t digits16(uint64_t v) {
  uint64_t high = v / TEN[8];
  int32x2_t x = vcreate_s32(high | (v - high * TEN[8]) << 32),
            q = vshr_n_s32(vqdmulh_n_s32(x, 1759218605), 13); // / 10000
  int32x4_t four = vzip1q_s32(vcombine_s32(q, q), vcombine_s32(vmls_n_s32(x, q, 10000), q));
  int16x8_t two =
      vreinterpretq_s16_s32(vmlaq_n_s32(vshlq_n_s32(four, 16), vqdmulhq_n_s32(four, 21474837), -6553599)); // / 100
  return vreinterpretq_u8_s16(vmlaq_n_s16(vshlq_n_s16(two, 8), vqdmulhq_n_s16(two, 3277), -2559));         // / 10
}
#endif

int64_t huz_fmt_uint(char *p, uint64_t v) {
  if (v < TEN[8]) return first_digits(p, v);
  if (v >= TEN[16]) {
    uint64_t high = v / TEN[16];
    int64_t n = first_digits(p, high);
    vst1q_u8((uint8_t *)p + n, vorrq_u8(digits16(v - high * TEN[16]), vdupq_n_u8('0')));
    return n + 16;
  }
  uint64_t high = v / TEN[8], low = digits8(v - high * TEN[8]) | ZEROS;
  int64_t n = first_digits(p, high);
  memcpy(p + n, &low, 8);
  return n + 8;
}

int64_t huz_fmt_int(char *p, int64_t v) {
  if (v >= 0) return huz_fmt_uint(p, (uint64_t)v);
  *p = '-';
  return 1 + huz_fmt_uint(p + 1, 0 - (uint64_t)v);
}

// ---------------------------------------------------------------- the shortest text
typedef struct {
  uint64_t m;
  int e;
} Dec; // m * 10^e

// The upper 64 of 192 bits of a product. If anything was cut off, the lowest bit is set.
static inline uint64_t times_odd(u128 g, uint64_t c) {
  u128 low = (u128)(uint64_t)g * c, high = (u128)(uint64_t)(g >> 64) * c + (uint64_t)(low >> 64);
  return (uint64_t)(high >> 64) | ((uint64_t)high > 1);
}

// The shortest decimal that lies closer to c * 2^q than to any other float of its kind, and of those the
// closest. `narrow`: c is the first of its power of two, so the next smaller float is only half as far.
static inline Dec shortest(uint64_t c, int q, bool narrow) {
  if (q <= 0 && q > -64 && !(c & ((1ull << -q) - 1))) return (Dec){c >> -q, 0}; // a whole number
  bool even = !(c & 1);                                // then the ends of the interval count too
  int k = (q * 1262611 - (narrow ? 524031 : 0)) >> 22; // log10 of the interval's width, rounded down
  int h = q + ((-k * 1741647) >> 19) + 1;
  const uint64_t *t = POW10[-k - POW10_MIN];
  u128 g = ((u128)t[0] << 64 | t[1]) + (-k < 0 || -k > 55); // rounded up
  uint64_t low = times_odd(g, (4 * c - 2 + narrow) << h) + !even;
  uint64_t v = times_odd(g, 4 * c << h);
  uint64_t high = times_odd(g, (4 * c + 2) << h) - !even;
  uint64_t s = v / 4;
  if (s >= 10) { // one digit less?
    uint64_t s10 = s / 10;
    bool down = low <= 40 * s10, up = 40 * s10 + 40 <= high;
    if (down != up) return (Dec){s10 + up, k + 1};
  }
  bool down = low <= 4 * s, up = 4 * s + 4 <= high;
  if (down != up) return (Dec){s + up, k};
  uint64_t middle = 4 * s + 2;
  return (Dec){s + (v > middle || (v == middle && (s & 1))), k};
}

// Where the characters of a text come from, for a number whose first digit stands for 10^x: 0 to 16 are the digits,
// 17 is a zero, 20 the point.
#define TEXT_DIGIT(i) ((i) <= 16 ? (i) : 17)
#define TEXT_AT(x, i)                                             \
  ((x) < 0          ? (i) == 1        ? 20                        \
                      : (i) < 1 - (x) ? 17                        \
                                      : TEXT_DIGIT((i) - 1 + (x)) \
            : (i) <= (x) ? TEXT_DIGIT(i)                          \
   : (i) == (x) + 1 ? 20                                          \
                    : TEXT_DIGIT((i) - 1))
#define TEXT_4(x, i) TEXT_AT(x, i), TEXT_AT(x, i + 1), TEXT_AT(x, i + 2), TEXT_AT(x, i + 3)
#define TEXT(x) {TEXT_4(x, 0), TEXT_4(x, 4), TEXT_4(x, 8), TEXT_4(x, 12), TEXT_4(x, 16), TEXT_4(x, 20)}
static const uint8_t LAYOUT[20][32] = {TEXT(-4), TEXT(-3), TEXT(-2), TEXT(-1), TEXT(0),  TEXT(1), TEXT(2),
                                       TEXT(3),  TEXT(4),  TEXT(5),  TEXT(6),  TEXT(7),  TEXT(8), TEXT(9),
                                       TEXT(10), TEXT(11), TEXT(12), TEXT(13), TEXT(14), TEXT(15)};

// Writes (10 * m + last) * 10^e without the zeros at its end, up to 24 bytes. m has 16 digits, or 15.
static inline char *put_float(char *p, uint64_t m, uint64_t last, int e) {
  bool less = m < TEN[15]; // then all digits stand one place further back
  int x = e + 16 - less;   // the first digit stands for 10^x
  uint8x16_t digit = digits16(m);
  uint64_t set = nibbles(vtstq_u8(digit, digit));
  int zeros = last ? 0 : 1 + (int)(__builtin_clzll(set) >> 2);
  uint8x16x2_t from = {
      {vorrq_u8(digit, vdupq_n_u8('0')), vcombine_u8(vcreate_u8(0x2e2e30303030u + last), vdup_n_u8(0))}};
  bool plain = x >= -4 && x < 16;
  const uint8_t *layout = LAYOUT[plain ? x + 4 : 4];
  uint8x16_t shift = vdupq_n_u8(less);
  vst1q_u8((uint8_t *)p, vqtbl2q_u8(from, vaddq_u8(vld1q_u8(layout), shift)));
  vst1_u8((uint8_t *)p + 16, vqtbl2_u8(from, vadd_u8(vld1_u8(layout + 16), vget_low_u8(shift))));
  int digits = 17 - less - zeros;
  if (plain) {
    int all = digits + 1 - (x < 0 ? x : 0), least = x + 3; // at least one digit behind the point
    return p + (all > least ? all : least);
  }
  p += digits > 1 ? digits + 1 : 1;
  *p++ = 'e';
  *p++ = x < 0 ? '-' : '+';
  if (x < 0) x = -x;
  if (x >= 100) *p++ = (char)('0' + x / 100), x %= 100;
  *p++ = (char)('0' + x / 10);
  *p++ = (char)('0' + x % 10);
  return p;
}

static __attribute__((noinline)) int64_t fmt_rest(char *p, uint64_t c, int q, bool narrow) {
  Dec d = shortest(c, q, narrow);
  int len = ((64 - __builtin_clzll(d.m)) * 1233) >> 12;
  len += d.m >= TEN[len];
  uint64_t m = d.m * TEN[17 - len];
  return put_float(p, m / 10, m % 10, d.e + len - 17) - p;
}

static __attribute__((noinline)) int64_t fmt_word(char *p, bool nan, const char *word) {
  memcpy(p - nan, word, 3);
  return 3;
}

int64_t huz_fmt_f64(char *p, double v) { // up to 24 bytes, may touch 32
  uint64_t w;
  memcpy(&w, &v, 8);
  int64_t sign = (int64_t)(w >> 63);
  *p = '-';
  p += sign;
  uint64_t c = w & ((1ull << 52) - 1);
  int q = (int)(w >> 52 & 2047);
  if (UNLIKELY(q - 1u >= 2046 || !c)) { // zero, a power of two, smaller than the normal numbers, no number
    if (q == 2047) return c ? fmt_word(p, sign, "nan") : sign + fmt_word(p, 0, "inf");
    if (!q && !c) return sign + fmt_word(p, 0, "0.0");
    return sign + fmt_rest(p, q ? c | 1ull << 52 : c, q ? q - 1075 : -1074, q > 1);
  }
  // One product instead of the three of shortest(): c * 2^q in units of 10^e with 64 bits behind the point, where
  // 10^e is 1 to 10 times the width of the interval. The last bits may be wrong; if that could matter, shortest() decides.
  c |= 1ull << 52, q -= 1075;
  int e = ((q * 1262611) >> 22) + 1, s = q + ((-e * 1741647) >> 19) + 4; // 0 to 3
  const uint64_t *t = POW10[-e - POW10_MIN];
  u128 u = (u128)(c << s) * t[0] + (uint64_t)((u128)(c << s) * t[1] >> 64);
  uint64_t m = (uint64_t)(u >> 67), part = (uint64_t)(u >> 3), half = t[0] >> (4 - s); // half the width
  u128 ten = (u128)part * 10;
  uint64_t last = (uint64_t)(ten >> 64), rest = (uint64_t)ten;
  if (UNLIKELY((part - half + 4 < 8) | (~part - half + 4 < 8) | (rest - (1ull << 63) + 32 < 64)))
    return sign + fmt_rest(p, c, q, false);
  bool down = part < half, up = ~part < half; // is m or m + 1 in the interval? If not, one more digit does.
  return sign + (put_float(p, m + up, (down | up) ? 0 : last + (rest >> 63), e - 1) - p);
}

int64_t huz_fmt_f32(char *p, double v) {
  float f = (float)v;
  uint32_t w;
  memcpy(&w, &f, 4);
  int64_t sign = w >> 31;
  *p = '-';
  p += sign;
  uint32_t c = w & 0x7fffff;
  int q = (int)(w >> 23 & 255);
  if (q == 255) return c ? fmt_word(p, sign, "nan") : sign + fmt_word(p, 0, "inf");
  if (!q && !c) return sign + fmt_word(p, 0, "0.0");
  return sign + fmt_rest(p, q ? c | 1u << 23 : c, q ? q - 150 : -149, q > 1 && !c);
}

static inline int64_t fmt_float(char *p, double v, bool single) {
  return single ? huz_fmt_f32(p, v) : huz_fmt_f64(p, v);
}

// ---------------------------------------------------------------- large whole numbers
// Enough for (2^54 - 1) * 5^1075, which has the digits of the smallest number that lies between two floats
typedef struct {
  int n;
  uint32_t w[80]; // the lowest first, without zeros at the end
} Natural;

static Natural natural(uint64_t v) { return (Natural){(v != 0) + (v >> 32 != 0), {(uint32_t)v, (uint32_t)(v >> 32)}}; }

static void natural_times(Natural *b, uint32_t k) {
  uint64_t carry = 0;
  for (int i = 0; i < b->n; i++) {
    carry += (uint64_t)b->w[i] * k;
    b->w[i] = (uint32_t)carry;
    carry >>= 32;
  }
  if (carry) b->w[b->n++] = (uint32_t)carry;
}

static void natural_times_five(Natural *b, int power) { // b * 5^power
  for (; power >= 13; power -= 13) natural_times(b, 1220703125);
  for (; power > 0; power--) natural_times(b, 5);
}

static void natural_double(Natural *b, int times) { // b * 2^times
  int words = times >> 5, bits = times & 31;
  if (!b->n) return;
  natural_times(b, 1u << bits);
  for (int i = b->n; i-- > 0;) b->w[i + words] = b->w[i];
  memset(b->w, 0, (size_t)words * 4);
  b->n += words;
}

static void natural_halve(Natural *b, int times) { // b / 2^times for times > 0, rounded, half to even
  int words = (times - 1) >> 5, bits = (times - 1) & 31, n = 0;
  uint32_t lost = 0; // anything below the last bit that is cut off?
  for (int i = 0; i < words && i < b->n; i++) lost |= b->w[i];
  for (int i = words; i < b->n; i++) {
    uint64_t two = b->w[i] | (uint64_t)(i + 1 < b->n ? b->w[i + 1] : 0) << 32;
    if (i == words) lost |= b->w[i] & ((1u << bits) - 1);
    b->w[n++] = (uint32_t)(two >> bits);
  }
  uint32_t carry = n ? b->w[0] & 1 & (b->w[0] >> 1 | (lost != 0)) : 0; // now 2 * b, cut off: round and halve
  for (int i = 0; i < n; i++) b->w[i] = b->w[i] >> 1 | (i + 1 < n ? b->w[i + 1] << 31 : 0);
  for (int i = 0; i < n && carry; i++) carry = !++b->w[i];
  if (carry) b->w[n++] = 1;
  while (n && !b->w[n - 1]) n--;
  b->n = n;
}

static char *natural_digits(Natural *b, char *end) { // in front of end; gives their start and uses b up
  while (b->n) {
    uint64_t rest = 0;
    for (int i = b->n; i-- > 0;) {
      rest = rest << 32 | b->w[i];
      b->w[i] = (uint32_t)(rest / 1000000000);
      rest %= 1000000000;
    }
    while (b->n && !b->w[b->n - 1]) b->n--;
    uint64_t low = digits8(rest % 100000000) | ZEROS;
    memcpy(end -= 8, &low, 8);
    *--end = (char)('0' + rest / 100000000);
    if (!b->n)
      while (*end == '0') end++;
  }
  return end;
}

// ---------------------------------------------------------------- a fixed number of digits
static const uint64_t FIVE[20] = {
    1ull,          5ull,           25ull,           125ull,          625ull,           3125ull,          15625ull,
    78125ull,      390625ull,      1953125ull,      9765625ull,      48828125ull,      244140625ull,     1220703125ull,
    6103515625ull, 30517578125ull, 152587890625ull, 762939453125ull, 3814697265625ull, 19073486328125ull};

static __attribute__((noinline)) int64_t fix_any(char *p, uint64_t c, int q, int d) { // c * 2^q with d digits
  char room[400], *end = room + sizeof room, *s;
  Natural b = natural(c);
  int zeros = q >= 0 ? d : 0; // digits behind the point of a whole number
  if (q >= 0) {
    natural_double(&b, q);
  } else { // c * 5^d * 2^(d + q)
    natural_times_five(&b, d);
    if (d + q >= 0)
      natural_double(&b, d + q);
    else
      natural_halve(&b, -(d + q));
  }
  s = natural_digits(&b, end);
  while (end - s <= d - zeros) *--s = '0'; // at least one digit in front of the point
  int64_t whole = end - s - (d - zeros), n = whole;
  memcpy(p, s, (size_t)whole);
  if (!d) return n;
  p[n++] = '.';
  memcpy(p + n, s + whole, (size_t)(d - zeros));
  memset(p + n, '0', (size_t)zeros);
  return n + d;
}

int64_t huz_fmt_fix(char *p, double v, int64_t digits) {
  uint64_t w;
  memcpy(&w, &v, 8);
  int d = (int)(digits < 0 ? 0 : digits > 40 ? 40 : digits), q = (int)(w >> 52 & 2047);
  uint64_t c = w & ((1ull << 52) - 1);
  if (q)
    c |= 1ull << 52;
  else
    q = 1;
  // |v| * 10^d is c * 5^d * 2^-s. The product fits, so the rounding is exact, half goes to even.
  int s = 1075 - q - d;
  if (d < 20 && s > 0 && q != 2047) {
    u128 x = (u128)c * FIVE[d], r = 0;
    if (s < 128) {
      u128 half = (u128)1 << (s - 1), cut = x & (2 * half - 1);
      r = x >> s;
      r += cut > half || (cut == half && (r & 1));
    }
    if (r >> 64 == 0) {
      char *start = p;
      if (w >> 63) *p++ = '-';
      p += huz_fmt_uint(p, (uint64_t)r / TEN[d]);
      if (!d) return p - start;
      uint64_t frac = (uint64_t)r % TEN[d];
      *p++ = '.';
      for (int left = d; left > 0;) { // 8 digits at a time, the first ones first
        int k = left > 8 ? 8 : left;
        left -= k;
        uint64_t part = digits8(frac / TEN[left]) | ZEROS;
        frac %= TEN[left];
        part >>= 8 * (8 - k);
        memcpy(p, &part, 8);
        p += k;
      }
      return p - start;
    }
  }
  int64_t sign = (int64_t)(w >> 63);
  if (q == 2047) return c != 1ull << 52 ? fmt_word(p, 0, "nan") : (*p = '-', sign + fmt_word(p + sign, 0, "inf"));
  *p = '-';
  return sign + fix_any(p + sign, c, q - 1075, d);
}

// ---------------------------------------------------------------- text to numbers
static inline bool all_digits(uint64_t w) {
  return ((w & 0xf0f0f0f0f0f0f0f0ull) | ((w + 0x0606060606060606ull) & 0xf0f0f0f0f0f0f0f0ull) >> 4) ==
         0x3333333333333333ull;
}

static inline uint64_t value8(uint64_t w) { // the reverse of digits8
  w = (w & 0x0f0f0f0f0f0f0f0full) * 2561 >> 8;
  w = (w & 0x00ff00ff00ff00ffull) * 6553601 >> 16;
  return (w & 0x0000ffff0000ffffull) * 42949672960001ull >> 32;
}

static inline uint32_t rd4(const char *p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}

// The number that the n digits in front of `end` stand for, 1 <= n <= 20; false if it is none, or too big.
// 20 bytes are read, whatever the length, and what does not belong to the text counts as zeros. So no
// branch depends on the length, which is hard to guess for the processor.
static const uint8_t WINDOW[40] = {[20 ... 39] = 0xff};

static __attribute__((no_sanitize("address"))) inline bool digits(const char *end, int64_t n, uint64_t *v) {
  static const uint8x16_t TENS = {10, 1, 10, 1, 10, 1, 10, 1, 10, 1, 10, 1, 10, 1, 10, 1};
  static const uint16x8_t HUNDREDS = {100, 1, 100, 1, 100, 1, 100, 1};
  static const uint32x4_t MYRIADS = {10000, 1, 10000, 1};
  char copy[20];
  if (UNLIKELY(((uintptr_t)end & 4095) < 20)) { // the memory in front of the text may not be readable
    memcpy(copy + 20 - n, end - n, (size_t)n);
    end = copy + 20;
  }
  const uint8_t *mask = WINDOW + n;
  uint8x16_t d = vandq_u8(veorq_u8(vld1q_u8((const uint8_t *)end - 16), vdupq_n_u8('0')), vld1q_u8(mask + 4));
  uint32_t a = (rd4(end - 20) ^ (uint32_t)ZEROS) & rd4((const char *)mask);
  uint32_t odd = (a | (a + 0x76767676u)) & 0x80808080u; // above 9
  uint64x2_t e = vpaddlq_u32(vmulq_u32(vpaddlq_u16(vmulq_u16(vpaddlq_u8(vmulq_u8(d, TENS)), HUNDREDS)), MYRIADS));
  a = a * 2561 >> 8 & 0x00ff00ffu;
  uint64_t top = (a * 6553601u) >> 16, w = vgetq_lane_u64(e, 0) * TEN[8] + vgetq_lane_u64(e, 1);
  bool big = top > 1844 || __builtin_add_overflow(top * TEN[16], w, v);
  return !((vmaxvq_u8(d) > 9) | (odd != 0) | big);
}

static inline HuzII parse_whole(const char *p, int64_t n, bool is_signed) {
  const char *end = p + n;
  bool neg = false;
  if (n > 0 && (*p == '+' || (*p == '-' && is_signed))) neg = *p == '-', n--;
  if (UNLIKELY(n > 20))
    while (n > 1 && end[-n] == '0') n--;
  uint64_t v;
  if (UNLIKELY(n < 1 || n > 20) || !digits(end, n, &v)) return (HuzII){0, 0};
  if (is_signed && v > (uint64_t)INT64_MAX + neg) return (HuzII){0, 0};
  return (HuzII){(int64_t)(neg ? 0 - v : v), 1};
}

HuzII huz_parse_int(const char *p, int64_t n) { return parse_whole(p, n, true); } // [+-] digits

HuzII huz_parse_uint(const char *p, int64_t n) { return parse_whole(p, n, false); } // [+] digits

// The f64 closest to w * 10^e, for w != 0, as bits.
#define INFINITE 0x7ff0000000000000

static inline uint64_t scale10(uint64_t w, int e) {
  if (UNLIKELY(e < -342)) return 0;
  if (UNLIKELY(e > 308)) return INFINITE;
  const uint64_t *t = POW10[e - POW10_MIN];
  u128 g = ((u128)t[0] << 64 | t[1]) + (e < 0 && e >= -27);
  int z = __builtin_clzll(w);
  w <<= z;
  u128 a = (u128)w * (uint64_t)(g >> 64);
  if (UNLIKELY(((uint64_t)(a >> 64) & 511) == 511))
    a += (uint64_t)((u128)w * (uint64_t)g >> 64); // the rest may change the result
  uint64_t high = (uint64_t)(a >> 64), low = (uint64_t)a;
  int up = (int)(high >> 63), sh = up + 9;
  uint64_t m = high >> sh; // 54 bits, one more than needed
  int x = ((217706 * e) >> 16) + 63 + up - z + 1023;
  if (UNLIKELY(x <= 0)) { // smaller than the normal numbers
    if (x < -62) return 0;
    m >>= 1 - x;
    m = (m + (m & 1)) >> 1;
    x = m >> 52 ? 1 : 0;
  } else {
    if (UNLIKELY(low <= 1 && e >= -4 && e <= 23 && (m & 3) == 1 && m << sh == high))
      m &= ~1ull; // exactly between two: to even
    m = (m + (m & 1)) >> 1;
    if (UNLIKELY(m >> 53)) m >>= 1, x++;
    if (UNLIKELY(x >= 2047)) return INFINITE;
  }
  return (m & ((1ull << 52) - 1)) | (uint64_t)x << 52;
}

// The number in the text lies between the float v and the next larger one: which is closer? The text has a
// digit and no sign, x is its exponent.
static uint64_t closer(uint64_t v, const char *s, const char *end, int x) {
  char room[800], *stop = room + sizeof room;
  int q = (int)(v >> 52), k = (q ? q : 1) - 1076; // the middle is m * 2^k
  uint64_t c = v & ((1ull << 52) - 1), m = (q ? c | 1ull << 52 : c) * 2 + 1;
  Natural b = natural(m);
  if (k >= 0)
    natural_double(&b, k);
  else
    natural_times_five(&b, -k); // and that times 10^k
  const char *mid = natural_digits(&b, stop);
  int64_t top = stop - mid + (k < 0 ? k : 0), mine = x; // the powers of ten just above both numbers
  bool point = false, started = false;
  for (; s < end && (*s | 32) != 'e'; s++) {
    if (*s == '.') {
      point = true;
      continue;
    }
    if (!started && *s == '0') {
      mine -= point;
      continue;
    }
    if (!started) { // the first digit that counts
      started = true;
      for (const char *t = s; t < end && !point && *t >= '0' && *t <= '9'; t++) mine++;
      if (mine != top) return v + (mine > top);
    }
    int other = mid < stop ? *mid++ : '0';
    if (*s != other) return v + (*s > other);
  }
  while (mid < stop)
    if (*mid++ != '0') return v;
  return v + (v & 1); // exactly in the middle: to even
}

static __attribute__((noinline)) HuzII
parse_any(const char *p, int64_t n) { // [+-] digits [. digits] [e [+-] digits], with a digit before the e
  static const double SMALL[23] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                                   1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
  const char *s = p, *end = p + n;
  bool neg = false, any = false, cut = false;
  uint64_t w = 0;
  int e = 0, x = 0, taken = 0; // digits in w, without zeros in front
  if (s < end && (*s == '-' || *s == '+')) neg = *s++ == '-';
  for (int part = 0; part < 2; part++) {
    if (part) {
      if (s == end || *s != '.') break;
      s++;
    }
    while (s < end) {
      if (end - s >= 8 && taken == 19 && all_digits(rd8(s))) {
        cut |= rd8(s) != ZEROS;
        e += part ? 0 : 8;
        s += 8;
        continue;
      }
      if (end - s >= 8 && taken <= 11 && all_digits(rd8(s))) {
        w = w * TEN[8] + value8(rd8(s));
        if (taken)
          taken += 8;
        else
          while (taken < 8 && w >= TEN[taken]) taken++;
        e -= part * 8;
        s += 8;
        any = true;
        continue;
      }
      unsigned d = (unsigned)(*s - '0');
      if (d > 9) break;
      any = true;
      s++;
      if (taken < 19)
        w = w * 10 + d, taken += w != 0, e -= part;
      else
        cut |= d != 0, e += !part;
    }
  }
  if (!any) return (HuzII){0, 0};
  if (s < end && (*s | 32) == 'e') {
    s++;
    bool down = false;
    if (s < end && (*s == '-' || *s == '+')) down = *s++ == '-';
    if (s == end) return (HuzII){0, 0};
    for (; s < end; s++) {
      unsigned d = (unsigned)(*s - '0');
      if (d > 9) return (HuzII){0, 0};
      if (x < 100000000) x = x * 10 + (int)d;
    }
    x = down ? -x : x;
    e += x;
  }
  if (s != end) return (HuzII){0, 0};
  uint64_t v;
  if (!w)
    v = 0;
  else if (!cut && w <= 1ull << 53 && e >= -22 && e <= 22) {
    double d = e < 0 ? (double)w / SMALL[-e] : (double)w * SMALL[e];
    memcpy(&v, &d, 8);
  } else {
    v = scale10(w, e);
    if (cut && v != scale10(w + 1, e)) v = closer(v, p + (*p == '-' || *p == '+'), end, x); // the others decide
  }
  return (HuzII){(int64_t)(v | (uint64_t)neg << 63), 1};
}

// Texts of up to 24 bytes behind the sign take a fixed number of steps for every length: where the digits end and
// where the point is, then the 24 digits in front of the end, without the point and with zeros in front of them.
// The rare others go to the function above: more digits, or a point behind 16 of them, or no number at all.
__attribute__((no_sanitize("address"))) HuzII huz_parse_f64(const char *text, int64_t len) {
#define ROW8(x) x, x + 1, x + 2, x + 3, x + 4, x + 5, x + 6, x + 7
  static const int8_t PLACE[48] = {ROW8(-24), ROW8(-16), ROW8(-8), ROW8(0), ROW8(8), ROW8(16)},
                      IN_FRONT[48] = {[0 ... 23] = -1};
#undef ROW8
  if (UNLIKELY(len < 1)) return (HuzII){0, 0};
  uint64_t minus = *text == '-', sign = minus | (*text == '+');
  const char *p = text + sign;
  int64_t n = len - (int64_t)sign;
  if (UNLIKELY((uint64_t)(n - 1) >= 24 || ((uintptr_t)p & 4095) > 4096 - 24))
    return parse_any(text, len); // the memory behind it may not be readable
  uint8x16_t a = veorq_u8(vld1q_u8((const uint8_t *)p), vdupq_n_u8('0'));
  uint8x8_t b = veor_u8(vld1_u8((const uint8_t *)p + 16), vdup_n_u8('0'));
  // 4 bits for each of the first 16 characters: is it a digit, is it a point? And 8 bits for each of the others.
  uint64_t points = nibbles(vceqq_u8(a, vdupq_n_u8('.' ^ '0'))), odd = ~(nibbles(vcleq_u8(a, vdupq_n_u8(9))) | points);
  uint64_t odd8 = vget_lane_u64(vreinterpret_u64_u8(vcgt_u8(b, vdup_n_u8(9))), 0);
  int64_t end = odd ? __builtin_ctzll(odd) >> 2 : 16 + (odd8 ? __builtin_ctzll(odd8) >> 3 : 8);
  end = end < n ? end : n;
  int64_t point = points ? __builtin_ctzll(points) >> 2 : 16;
  bool has = point < end && points;
  int64_t behind = has ? end - 1 - point : 24; // so many digits stand behind the point
  points &= 0x1111111111111111;
  points = end < 16 ? points << (64 - 4 * end) : points; // those in front of the end: one at most
  if (UNLIKELY(end - has < 1 || (points & (points - 1)))) return parse_any(text, len);
  int e = has ? -(int)behind : 0;
  if (end != n) {
    const char *s = p + end, *stop = p + n;
    bool down = false;
    int x = 0;
    if ((*s++ | 32) != 'e') return parse_any(text, len);
    if (s < stop && (*s == '-' || *s == '+')) down = *s++ == '-';
    if (s == stop || stop - s > 5) return parse_any(text, len);
    for (; s < stop; s++) {
      unsigned d = (unsigned)(*s - '0');
      if (d > 9) return (HuzII){0, 0};
      x = x * 10 + (int)d;
    }
    e += down ? -x : x;
  }
  uint8x16x2_t from = {{a, vcombine_u8(b, vdup_n_u8(0))}};
  uint8x16_t low =
      vqtbl2q_u8(from, vreinterpretq_u8_s8(vaddq_s8(vld1q_s8(PLACE + end + 8), vld1q_s8(IN_FRONT + behind + 8))));
  uint8x8_t high = vqtbl2_u8(from, vreinterpret_u8_s8(vadd_s8(vld1_s8(PLACE + end), vld1_s8(IN_FRONT + behind))));
  // Of the four digits abcd the first three become one number in one step. So 8 digits are abc * 10^5 + d * 10^4 + efg * 10 + h.
  static const uint8x16_t THREE = {100, 10, 1, 0, 100, 10, 1, 0, 100, 10, 1, 0, 100, 10, 1, 0};
  static const uint32x4_t OF_THREE = {100000, 10, 100000, 10}, OF_ONE = {10000, 1, 10000, 1};
  uint32x4_t three = vdotq_u32(vdupq_n_u32(0), low, THREE), one = vshrq_n_u32(vreinterpretq_u32_u8(low), 24);
  uint32x4_t part = vmlaq_u32(vmulq_u32(one, OF_ONE), three, OF_THREE);
  uint64_t eight = vgetq_lane_u64(vreinterpretq_u64_u32(vpaddq_u32(part, part)), 0);
  uint32x2_t first = vmla_u32(vmul_u32(vshr_n_u32(vreinterpret_u32_u8(high), 24), vget_low_u32(OF_ONE)),
                              vdot_u32(vdup_n_u32(0), high, vget_low_u8(THREE)), vget_low_u32(OF_THREE));
  uint64_t top = vget_lane_u32(vpadd_u32(first, first), 0);
  if (UNLIKELY(top > 1843)) return parse_any(text, len);
  uint64_t w = top * TEN[16] + ((uint64_t)(uint32_t)eight * 100000000 + (eight >> 32));
  return (HuzII){(int64_t)((w ? scale10(w, e) : 0) | minus << 63), 1};
}
