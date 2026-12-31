// rt_text.h - part of rt.c: is a text UTF-8, are two texts equal, bytes as hexadecimal digits and back, and
// whole numbers of 1 to 10 bytes.
typedef uint8x16_t Lanes;
#define LOAD(p) vld1q_u8((const uint8_t *)(p))
#define EACH(x) vdupq_n_u8(x)

// ---------------------------------------------------------------- UTF-8
// A byte of a text is plain (up to 7F), a further byte of a character (80 to BF) or the first byte of a
// character of 2 (C2 to DF), 3 (E0 to EF) or 4 bytes (F0 to F4). Wrong is
//   - a further byte that no first byte asks for, or none where one is asked for
//   - C0 and C1; E0 before 80 to 9F; F0 before 80 to 8F: a character in more bytes than it needs
//   - ED before A0 to BF: the numbers D800 to DFFF, halves of a pair in UTF-16
//   - F4 before 90 to BF, F5 to FF: numbers above 10FFFF
//
// Short texts: 16 bytes at a time with three small tables (J. Keiser, D. Lemire, "Validating UTF-8 in less
// than one instruction per byte"). Each bit of an entry stands for one mistake that two bytes in a row can
// show. The mistake is there if all three have the bit: for the upper and the lower half of the first byte
// and for the upper half of the second. The top bit is no mistake but says that both are further bytes,
// which must be so for the third and the fourth byte of a character and nowhere else.
enum { U_MISSING = 1, U_EXTRA = 2, U_LONG2 = 4, U_LONG3 = 8, U_LONG4 = 16, U_PAIR = 32, U_BIG = 64, U_BOTH = 128 };

#define U_ANY (U_MISSING | U_EXTRA | U_BOTH)
#define U_4F \
  (U_ANY | U_LONG4 | U_BIG) // F5 to FF: too big before 90 to BF, and before 80 to 8F they share a bit with F0
static const uint8_t UTF8_FIRST_HIGH[16] = {U_EXTRA,
                                            U_EXTRA,
                                            U_EXTRA,
                                            U_EXTRA,
                                            U_EXTRA,
                                            U_EXTRA,
                                            U_EXTRA,
                                            U_EXTRA,
                                            U_BOTH,
                                            U_BOTH,
                                            U_BOTH,
                                            U_BOTH,
                                            U_MISSING | U_LONG2,
                                            U_MISSING,
                                            U_MISSING | U_LONG3 | U_PAIR,
                                            U_MISSING | U_LONG4 | U_BIG};
static const uint8_t UTF8_FIRST_LOW[16] = {U_ANY | U_LONG2 | U_LONG3 | U_LONG4,
                                           U_ANY | U_LONG2,
                                           U_ANY,
                                           U_ANY,
                                           U_ANY | U_BIG,
                                           U_4F,
                                           U_4F,
                                           U_4F,
                                           U_4F,
                                           U_4F,
                                           U_4F,
                                           U_4F,
                                           U_4F,
                                           U_4F | U_PAIR,
                                           U_4F,
                                           U_4F};
#define U_FURTHER (U_EXTRA | U_LONG2 | U_BOTH)
static const uint8_t UTF8_SECOND_HIGH[16] = {U_MISSING,
                                             U_MISSING,
                                             U_MISSING,
                                             U_MISSING,
                                             U_MISSING,
                                             U_MISSING,
                                             U_MISSING,
                                             U_MISSING,
                                             U_FURTHER | U_LONG3 | U_LONG4,
                                             U_FURTHER | U_LONG3 | U_BIG,
                                             U_FURTHER | U_PAIR | U_BIG,
                                             U_FURTHER | U_PAIR | U_BIG,
                                             U_MISSING,
                                             U_MISSING,
                                             U_MISSING,
                                             U_MISSING};

// Not zero where a byte does not fit the three before it: `b1` are the bytes one place earlier, and so on.
static inline Lanes utf8_wrong16(Lanes b, Lanes b1, Lanes b2, Lanes b3) {
  Lanes two = vandq_u8(vqtbl1q_u8(LOAD(UTF8_FIRST_HIGH), vshrq_n_u8(b1, 4)),
                       vqtbl1q_u8(LOAD(UTF8_FIRST_LOW), vandq_u8(b1, EACH(15))));
  Lanes later = vorrq_u8(vcgeq_u8(b2, EACH(0xE0)), vcgeq_u8(b3, EACH(0xF0)));
  return veorq_u8(vandq_u8(two, vqtbl1q_u8(LOAD(UTF8_SECOND_HIGH), vshrq_n_u8(b, 4))), vandq_u8(later, EACH(U_BOTH)));
}

// Longer texts: 128 bytes at a time, turned into 8 vectors: all top bits, all second bits and so on. Then
// one logical instruction answers a question about 128 bytes, and all rules together take about as many of
// them as turning the bytes takes. That is two thirds of the work of the tables.
//
// The bytes p[3] to p[126] are checked; the others only as neighbours. *plain: are all of them below 80?
static inline Lanes utf8_wrong128(const char *p, bool *plain) {
  Lanes v[8], high[4], low[4];
  for (int i = 0; i < 8; i++) v[i] = LOAD(p + 16 * i);
  for (int i = 0; i < 4; i++) high[i] = vsriq_n_u8(v[i], v[i + 4], 4), low[i] = vsliq_n_u8(v[i + 4], v[i], 4);
#define UPPER(x, y, mask, n) vbslq_u8(EACH(mask), x, vshrq_n_u8(y, n)) // from two vectors with groups of 2n bits:
#define LOWER(x, y, mask, n) vbslq_u8(EACH(mask), vshlq_n_u8(x, n), y) // the upper n of each group, and the lower n
  Lanes ab0 = UPPER(high[0], high[2], 0xCC, 2), cd0 = LOWER(high[0], high[2], 0xCC, 2);
  Lanes ab1 = UPPER(high[1], high[3], 0xCC, 2), cd1 = LOWER(high[1], high[3], 0xCC, 2);
  Lanes ef0 = UPPER(low[0], low[2], 0xCC, 2), gh0 = LOWER(low[0], low[2], 0xCC, 2);
  Lanes ef1 = UPPER(low[1], low[3], 0xCC, 2), gh1 = LOWER(low[1], low[3], 0xCC, 2);
  // The bits of a byte are called abcdefgh. In all these vectors byte 16 * i + k of the text is bit 7 - i of lane k.
  Lanes a = UPPER(ab0, ab1, 0xAA, 1), b = LOWER(ab0, ab1, 0xAA, 1), c = UPPER(cd0, cd1, 0xAA, 1),
        d = LOWER(cd0, cd1, 0xAA, 1);
  Lanes e = UPPER(ef0, ef1, 0xAA, 1), f = LOWER(ef0, ef1, 0xAA, 1), g = UPPER(gh0, gh1, 0xAA, 1),
        h = LOWER(gh0, gh1, 0xAA, 1);
#undef UPPER
#undef LOWER
#define BEFORE(x, n) vextq_u8(vshrq_n_u8(x, 1), x, 16 - (n)) // what x says about the byte n places earlier
#define AFTER(x) vextq_u8(x, vshlq_n_u8(x, 1), 1)            // and about the next byte
  Lanes first2 = vandq_u8(a, b), first3 = vandq_u8(first2, c),
        first4 = vandq_u8(first3, d); // of 2 to 4, 3 to 4, 4 bytes
  // Two of the three can only ask for the same further byte if the one between them is missing. Then the
  // mistake shows there, so "exclusive or" does for "or".
  Lanes asked = veor3q_u8(BEFORE(first2, 1), BEFORE(first3, 2), BEFORE(first4, 3));
  Lanes wrong = veorq_u8(vbicq_u8(a, b), asked);
  // The number of a character of 4 bytes starts with the 5 bits fghcd, c and d from the second byte. Right is
  // 1 to 16: f is set if and only if the others are not. And e must not be set.
  Lanes c2 = AFTER(c), cd2 = AFTER(vorrq_u8(c, d));
  Lanes right4 = vbicq_u8(veorq_u8(f, vorrq_u8(vorrq_u8(g, h), cd2)), e);
  Lanes wrong4 = vbicq_u8(first4, right4);
  // Of 3 bytes it starts with efghc. Wrong is 0 (too long) and 11011 (half a pair): g is 0, the others are equal.
  // Of 2 bytes it starts with defg. Wrong is 0.
  Lanes both = vbicq_u8(first2, vorrq_u8(vorrq_u8(d, g), veorq_u8(e, f)));
  Lanes wrong3 = vbicq_u8(vbicq_u8(vandq_u8(both, c), veorq_u8(e, h)), veorq_u8(e, c2));
  Lanes wrong2 = vbicq_u8(both, vorrq_u8(c, e));
  *plain = !vgetq_lane_u64(vreinterpretq_u64_u8(vpmaxq_u8(a, a)), 0);
  static const uint8_t INSIDE[16] = {127, 127, 127, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 254};
  return vandq_u8(vorrq_u8(wrong, veor3q_u8(wrong2, wrong3, wrong4)),
                  LOAD(INSIDE)); // each byte breaks one rule at most
#undef BEFORE
#undef AFTER
}

static inline bool plain128(const char *p) {
  Lanes any = LOAD(p);
  for (int i = 1; i < 8; i++) any = vorrq_u8(any, LOAD(p + 16 * i));
  return vmaxvq_u8(any) < 0x80;
}

// The first n bytes, 1 to 15, and zeros behind them.
static __attribute__((no_sanitize("address"))) inline Lanes load_short(const char *p, int64_t n) {
  char copy[16];
  if (UNLIKELY(((uintptr_t)p & 4095) > 4080)) { // the memory behind the text may not be readable
    memcpy(copy, p, (size_t)n);
    p = copy;
  }
  return vbicq_u8(LOAD(p), LOAD(WINDOW + 20 - n));
}

int64_t huz_utf8(const char *p, int64_t n) { // 1 if the text is UTF-8
#define CHECK16(q) wrong = vorrq_u8(wrong, utf8_wrong16(LOAD(q), LOAD((q) - 1), LOAD((q) - 2), LOAD((q) - 3)))
#define CHECK_FIRST(v) wrong = utf8_wrong16(v, vextq_u8(wrong, v, 15), vextq_u8(wrong, v, 14), vextq_u8(wrong, v, 13))
  Lanes wrong = EACH(0);
  char copy[16 + 32];
  if (n < 19) { // The zeros behind the text show if its last character is not whole.
    if (n < 1) return 1;
    if (LIKELY(n < 16)) {
      Lanes v = load_short(p, n);
      CHECK_FIRST(v);
      return vmaxvq_u8(wrong) == 0;
    }
    memset(copy, 0, sizeof copy);
    memcpy(copy + 16, p, (size_t)n);
    p = copy + 16, n = 32;
  }
  // What lies in front of `at` is right, and so is what its last characters ask of the bytes behind them.
  int64_t at = 0;
  int calm = 1, need = 1; // so many blocks in a row were plain; so many must be before the quick loop is tried
  for (;;) {
    if (calm >= need) {
      int64_t from = at;
      while (at + 128 <= n && plain128(p + at)) at += 128;
      need = at - from >= 256 ? 1 : 4; // a short run saves less than two branches cost that nobody can foresee
      calm = 0;
    }
    if (!at) {
      Lanes v = LOAD(p);
      CHECK_FIRST(v);
      CHECK16(p + 3);
      at = 16;
    }
    if (at + 125 > n) break;
    bool plain;
    wrong = vorrq_u8(wrong, utf8_wrong128(p + at - 3, &plain));
    calm = plain ? calm + 1 : 0;
    at += 124;
  }
  bool ignore;
  if (n - at > 64 && n >= 128) wrong = vorrq_u8(wrong, utf8_wrong128(p + n - 128, &ignore)), at = n - 16;
  for (; at + 16 <= n; at += 16) CHECK16(p + at);
  if (at < n) CHECK16(p + n - 16);
  bool open = (uint8_t)p[n - 1] >= 0xC0 || (uint8_t)p[n - 2] >= 0xE0 ||
              (uint8_t)p[n - 3] >= 0xF0; // the last character is not whole
  return !open && vmaxvq_u8(wrong) == 0;
#undef CHECK16
#undef CHECK_FIRST
}

// ---------------------------------------------------------------- equal or not
// Short blocks without a loop: a load from the front and one from the back that may overlap. Long ones 128 bytes
// at a time with one branch for all of them, where the C library has one for each 16.
#define DIFFER(i) veorq_u8(LOAD(a + (i)), LOAD(b + (i)))
#define DIFFER2(i) vorrq_u8(DIFFER(i), DIFFER((i) + 16))
#define NONE(d) (vmaxvq_u32(vreinterpretq_u32_u8(d)) == 0)

static __attribute__((noinline)) bool same_long(const char *a, const char *b, int64_t n) { // n > 32
  int64_t i = 0;
  for (; i + 128 < n; i += 128)
    if (!NONE(vorrq_u8(vorrq_u8(DIFFER2(i), DIFFER2(i + 32)), vorrq_u8(DIFFER2(i + 64), DIFFER2(i + 96)))))
      return false;
  for (; i + 32 < n; i += 32)
    if (!NONE(DIFFER2(i))) return false;
  return NONE(DIFFER2(n - 32));
}

static inline bool same(const char *a, const char *b, int64_t n) {
  if (n >= 8) {
    if (n > 32) return same_long(a, b, n);
    if (n > 16) {
      uint64x2_t d = vreinterpretq_u64_u8(vorrq_u8(DIFFER(0), DIFFER(n - 16)));
      return !(vgetq_lane_u64(d, 0) | vgetq_lane_u64(d, 1));
    }
    return !((rd8(a) ^ rd8(b)) | (rd8(a + n - 8) ^ rd8(b + n - 8)));
  }
  if (n >= 4) {
    uint32_t x, y, u, v;
    memcpy(&x, a, 4), memcpy(&y, b, 4), memcpy(&u, a + n - 4, 4), memcpy(&v, b + n - 4, 4);
    return !((x ^ y) | (u ^ v));
  }
  return n == 0 || !((a[0] ^ b[0]) | (a[n >> 1] ^ b[n >> 1]) | (a[n - 1] ^ b[n - 1]));
}

#undef DIFFER
#undef DIFFER2
#undef NONE

// ---------------------------------------------------------------- hexadecimal digits
static const uint8_t HEX_DIGIT[17] = "0123456789abcdef";
// What the character '0' + i stands for, with the top bit set; 0 if it is no digit.
static const uint8_t HEX_VALUE[64] = {
    128, 129, 130, 131, 132, 133, 134, 135, 136, 137, ['A' - '0'] = 138, 139, 140, 141, 142, 143, ['a' - '0'] = 138,
    139, 140, 141, 142, 143};

static inline void hex16(char *out, const char *p) {
  Lanes v = LOAD(p), high = vshrq_n_u8(v, 4), low = vandq_u8(v, EACH(15)), digit = LOAD(HEX_DIGIT);
  vst1q_u8((uint8_t *)out, vqtbl1q_u8(digit, vzip1q_u8(high, low)));
  vst1q_u8((uint8_t *)out + 16, vqtbl1q_u8(digit, vzip2q_u8(high, low)));
}

HuzPN huz_hex(const char *p, int64_t n) { // two digits for each byte -> new text, its length
  char *out = huz_alloc(2 * n);
  int64_t i = 0;
  for (; i + 16 <= n; i += 16) hex16(out + 2 * i, p + i);
  if (i && i < n) hex16(out + 2 * n - 32, p + n - 16), i = n;
  for (; i < n; i++) out[2 * i] = (char)HEX_DIGIT[(uint8_t)p[i] >> 4], out[2 * i + 1] = (char)HEX_DIGIT[p[i] & 15];
  return (HuzPN){out, 2 * n};
}

static inline Lanes unhex32(uint8_t *out, const char *p, uint8x16x4_t value) { // top bits: are these digits?
  Lanes x = LOAD(p), y = LOAD(p + 16);
  Lanes a = vqtbl4q_u8(value, vsubq_u8(vuzp1q_u8(x, y), EACH('0'))),
        b = vqtbl4q_u8(value, vsubq_u8(vuzp2q_u8(x, y), EACH('0')));
  vst1q_u8(out, vsliq_n_u8(b, a, 4));
  return vandq_u8(a, b);
}

HuzPN huz_unhex(const char *p,
                int64_t n) { // digits, upper or lower case -> new block, its bytes; NULL if a digit is wrong or missing
  if (n & 1) return (HuzPN){NULL, 0};
  uint8_t *out = huz_alloc(n / 2);
  Lanes right = EACH(255);
  uint8_t rest = 255;
  int64_t i = 0;
  const uint8x16x4_t value = vld1q_u8_x4(HEX_VALUE);
  for (; i + 32 <= n; i += 32) right = vandq_u8(right, unhex32(out + i / 2, p + i, value));
  if (i && i < n) right = vandq_u8(right, unhex32(out + n / 2 - 16, p + n - 32, value)), i = n;
  for (; i < n; i += 2) {
    uint8_t a = (uint8_t)(p[i] - '0'), b = (uint8_t)(p[i + 1] - '0');
    a = a < 64 ? HEX_VALUE[a] : 0, b = b < 64 ? HEX_VALUE[b] : 0;
    out[i / 2] = (uint8_t)(a << 4 | (b & 15));
    rest &= a & b;
  }
  if ((vminvq_u8(right) & rest) >> 7) return (HuzPN){out, n / 2};
  huz_free(out, n / 2);
  return (HuzPN){NULL, 0};
}

// ---------------------------------------------------------------- packed whole numbers
// Whole numbers in as few bytes as they need: 7 bits in each byte, the lowest first, and the top bit set in every byte
// but the last (LEB128, "varint"). All lengths up to 8 bytes take the same few steps, without a branch: where a number
// ends is what a processor cannot foresee.
#define TOPS 0x8080808080808080u

static __attribute__((noinline)) int64_t pack_slow(char *p, uint64_t v) { // 9 or 10 bytes
  int64_t n = 0;
  for (; v >= 128; v >>= 7) p[n++] = (char)(v | 128);
  p[n++] = (char)v;
  return n;
}

int64_t huz_pack(char *p, uint64_t v) { // -> the number of bytes, 1 to 10. Up to 10 bytes of room are used.
  if (UNLIKELY(v >> 56)) return pack_slow(p, v);
  int64_t n = (70 - __builtin_clzll(v | 1)) / 7;
  v = (v & 0x000000000FFFFFFF) | (v & 0x00FFFFFFF0000000) << 4; // two halves of 28 bits, four of 14, eight of 7
  v = (v & 0x00003FFF00003FFF) | (v & 0x0FFFC0000FFFC000) << 2;
  v = (v & 0x007F007F007F007F) | (v & 0x3F803F803F803F80) << 1;
  v |= TOPS & ((1ull << (8 * n - 8)) - 1);
  memcpy(p, &v, 8);
  return n;
}

static __attribute__((noinline)) HuzII unpack_slow(const char *p, int64_t n) { // all that is rare
  uint64_t v = 0;
  for (int64_t i = 0; i < n && i < 10; i++) {
    uint64_t b = (uint8_t)p[i];
    if (i == 9 && b > 1) break; // more than 64 bits
    v |= (b & 127) << 7 * i;
    if (b < 128) return b || !i ? (HuzII){(int64_t)v, i + 1} : (HuzII){0, 0}; // a zero at the end was not needed
  }
  return (HuzII){0, 0};
}

// The number at the start of the n bytes at p -> its value and its number of bytes; 0 bytes if there is no whole number,
// if it is longer than it needs to be or does not fit 64 bits.
HuzII huz_unpack(const char *p, int64_t n) {
  if (UNLIKELY(n < 8)) return unpack_slow(p, n);
  uint64_t v = rd8(p), stop = ~v & TOPS;
  if (UNLIKELY(!stop)) return unpack_slow(p, n);
  int64_t k = __builtin_ctzll(stop) >> 3; // the last byte. A zero there was not needed, unless it is the only one.
  if (UNLIKELY(!(v >> 8 * k & 127) & (k > 0))) return unpack_slow(p, n);
  v &= stop ^ (stop - 1);
  v = (v & 0x007F007F007F007F) | (v & 0x7F007F007F007F00) >> 1;
  v = (v & 0x00003FFF00003FFF) | (v & 0x3FFF00003FFF0000) >> 2;
  v = (v & 0x000000000FFFFFFF) | (v & 0x0FFFFFFF00000000) >> 4;
  return (HuzII){(int64_t)v, k + 1};
}
