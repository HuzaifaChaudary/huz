// rt_mem.h - part of rt.c in programs that have no C library: the functions that every compiler expects to exist.
//
// Short sizes are the common case: they take two overlapping moves of a fixed size, without a loop.
#define NO_CALLS __attribute__((no_builtin, used, retain)) // or the compiler would turn memcpy into a call of memcpy

typedef uint64_t __attribute__((may_alias, aligned(1))) U8;
typedef uint32_t __attribute__((may_alias, aligned(1))) U4;
typedef uint16_t __attribute__((may_alias, aligned(1))) U2;
typedef uint8_t __attribute__((may_alias, aligned(1), vector_size(16))) V16;
typedef uint8_t __attribute__((may_alias, aligned(1), vector_size(32))) V32;
#define AT(T, p, i) (*(T *)((char *)(uintptr_t)(p) + (i)))

NO_CALLS void *memmove(void *to, const void *from, size_t n) {
  char *d = to;
  const char *s = from;
  if (n <= 16) {
    if (n >= 8) {
      const uint64_t a = AT(U8, s, 0), b = AT(U8, s, n - 8);
      AT(U8, d, 0) = a, AT(U8, d, n - 8) = b;
    } else if (n >= 4) {
      const uint32_t a = AT(U4, s, 0), b = AT(U4, s, n - 4);
      AT(U4, d, 0) = a, AT(U4, d, n - 4) = b;
    } else if (n) {
      const char a = s[0], b = s[n / 2], c = s[n - 1];
      d[0] = a, d[n / 2] = b, d[n - 1] = c;
    }
    return to;
  }
  if (n <= 32) {
    const V16 a = AT(V16, s, 0), b = AT(V16, s, n - 16);
    AT(V16, d, 0) = a, AT(V16, d, n - 16) = b;
    return to;
  }
  if (n <= 64) {
    const V32 a = AT(V32, s, 0), b = AT(V32, s, n - 32);
    AT(V32, d, 0) = a, AT(V32, d, n - 32) = b;
    return to;
  }
  if (n <= 128) {
    const V32 a = AT(V32, s, 0), b = AT(V32, s, 32), x = AT(V32, s, n - 64), y = AT(V32, s, n - 32);
    AT(V32, d, 0) = a, AT(V32, d, 32) = b, AT(V32, d, n - 64) = x, AT(V32, d, n - 32) = y;
    return to;
  }
  // Blocks of 64 bytes to aligned places; the two ends are read first and written last.
  if ((uintptr_t)d - (uintptr_t)s >= n) { // forwards, unless that would overwrite what is still to be read
    const V32 x = AT(V32, s, n - 64), y = AT(V32, s, n - 32), first = AT(V32, s, 0);
    char *const end = d + n;
    const size_t skip = 32 - ((uintptr_t)d & 31);
    char *p = d + skip;
    for (s += skip; p < end - 64; p += 64, s += 64) {
      const V32 a = AT(V32, s, 0), b = AT(V32, s, 32);
      AT(V32, p, 0) = a, AT(V32, p, 32) = b;
    }
    AT(V32, d, 0) = first, AT(V32, end, -64) = x, AT(V32, end, -32) = y;
  } else {
    const V32 x = AT(V32, s, 0), y = AT(V32, s, 32), last = AT(V32, s, n - 32);
    char *const end = d + n;
    const size_t skip = (uintptr_t)end & 31;
    char *p = end - skip;
    for (s += n - skip; p > d + 64; p -= 64, s -= 64) {
      const V32 a = AT(V32, s, -32), b = AT(V32, s, -64);
      AT(V32, p, -32) = a, AT(V32, p, -64) = b;
    }
    AT(V32, end, -32) = last, AT(V32, d, 0) = x, AT(V32, d, 32) = y;
  }
  return to;
}

NO_CALLS void *memcpy(void *restrict to, const void *restrict from, size_t n) { return memmove(to, from, n); }

NO_CALLS void *memset(void *to, int c, size_t n) {
  char *d = to;
  const uint64_t w = (uint8_t)c * 0x0101010101010101ull;
  if (n < 16) {
    if (n >= 8)
      AT(U8, d, 0) = w, AT(U8, d, n - 8) = w;
    else if (n >= 4)
      AT(U4, d, 0) = (uint32_t)w, AT(U4, d, n - 4) = (uint32_t)w;
    else if (n)
      d[0] = (char)c, d[n / 2] = (char)c, d[n - 1] = (char)c;
    return to;
  }
  const uint8_t b = (uint8_t)c;
  const V16 v = {b, b, b, b, b, b, b, b, b, b, b, b, b, b, b, b};
  if (n <= 32) {
    AT(V16, d, 0) = v, AT(V16, d, n - 16) = v;
    return to;
  }
  const V32 u = __builtin_shufflevector(v, v, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0, 1, 2, 3, 4, 5, 6,
                                        7, 8, 9, 10, 11, 12, 13, 14, 15);
  char *const end = d + n;
  AT(V32, d, 0) = u;
  for (char *p = d + 32 - ((uintptr_t)d & 31); p < end - 32; p += 32) AT(V32, p, 0) = u;
  AT(V32, end, -32) = u;
  return to;
}

NO_CALLS int memcmp(const void *x, const void *y, size_t n) {
  const uint8_t *a = x, *b = y;
  size_t i = 0;
  for (; i + 16 <= n; i += 16) {
    const uint8x16_t same = vceqq_u8(vld1q_u8(a + i), vld1q_u8(b + i));
    const uint64_t other = ~nibbles(same);
    if (other) {
      i += (size_t)__builtin_ctzll(other) / 4;
      return a[i] - b[i];
    }
  }
  for (; i + 8 <= n; i += 8) {
    const uint64_t u = __builtin_bswap64(AT(U8, a, i)), v = __builtin_bswap64(AT(U8, b, i));
    if (u != v) return u < v ? -1 : 1;
  }
  for (; i < n; i++)
    if (a[i] != b[i]) return a[i] - b[i];
  return 0;
}

NO_CALLS int bcmp(const void *x, const void *y, size_t n) { return memcmp(x, y, n); }

NO_CALLS void *memchr(const void *x, int c, size_t n) {
  const uint8_t *p = x;
  size_t i = 0;
  const uint8x16_t v = vdupq_n_u8((uint8_t)c);
  for (; i + 16 <= n; i += 16) {
    const uint64_t hit = nibbles(vceqq_u8(vld1q_u8(p + i), v));
    if (hit) return (void *)(uintptr_t)(p + i + __builtin_ctzll(hit) / 4);
  }
  for (; i < n; i++)
    if (p[i] == (uint8_t)c) return (void *)(uintptr_t)(p + i);
  return NULL;
}

NO_CALLS size_t strlen(const char *s) {
  size_t n = 0;
  while (s[n]) n++;
  return n;
}

#undef AT

#if defined _WIN32 && !defined HUZ_LINKED // for what clang makes of huz programs: it calls as on Linux (exe_pe.h)
#define FOR_HUZ __attribute__((sysv_abi, used))

FOR_HUZ void *sysv_memmove(void *to, const void *from, size_t n) { return memmove(to, from, n); }

FOR_HUZ void *sysv_memcpy(void *to, const void *from, size_t n) { return memmove(to, from, n); }

FOR_HUZ void *sysv_memset(void *to, int v, size_t n) { return memset(to, v, n); }

FOR_HUZ int sysv_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }

FOR_HUZ int sysv_bcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }

FOR_HUZ void *sysv_memchr(const void *p, int c, size_t n) { return memchr(p, c, n); }

FOR_HUZ size_t sysv_strlen(const char *s) { return strlen(s); }
#endif
