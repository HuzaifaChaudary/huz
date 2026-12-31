// sha256.h - SHA-256: names for what was built from the same inputs, and the signatures that macOS wants.
//
// macOS brings it along. Elsewhere it is done here, with the instructions that most processors have for it.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>

typedef CC_SHA256_CTX Sha;

static inline void sha_start(Sha *s) { CC_SHA256_Init(s); }

static inline void sha_add(Sha *s, const void *p, size_t n) {
  for (; n > 1 << 30; p = (const char *)p + (1 << 30), n -= 1 << 30) CC_SHA256_Update(s, p, 1 << 30);
  CC_SHA256_Update(s, p, (CC_LONG)n);
}

static inline void sha_end(Sha *s, uint8_t out[32]) { CC_SHA256_Final(out, s); }

#else
typedef struct {
  uint32_t h[8];
  uint64_t bytes;
  uint8_t rest[64];
} Sha;

static const uint32_t SHA_K[64] __attribute__((aligned(16))) = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

static inline uint32_t sha_rot(uint32_t x, int n) { return x >> n | x << (32 - n); }

static void sha_plain(uint32_t h[8], const uint8_t *p, size_t blocks) {
  for (; blocks; blocks--, p += 64) {
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++) memcpy(&w[i], p + 4 * i, 4), w[i] = __builtin_bswap32(w[i]);
    for (int i = 16; i < 64; i++) {
      uint32_t a = w[i - 15], b = w[i - 2];
      w[i] = w[i - 16] + w[i - 7] + (sha_rot(a, 7) ^ sha_rot(a, 18) ^ a >> 3) +
             (sha_rot(b, 17) ^ sha_rot(b, 19) ^ b >> 10);
    }
    memcpy(v, h, 32);
    for (int i = 0; i < 64; i++) {
      uint32_t a = v[0], e = v[4];
      uint32_t t = v[7] + (sha_rot(e, 6) ^ sha_rot(e, 11) ^ sha_rot(e, 25)) + ((e & v[5]) ^ (~e & v[6])) + SHA_K[i] +
                   w[i];
      uint32_t u = (sha_rot(a, 2) ^ sha_rot(a, 13) ^ sha_rot(a, 22)) + ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));
      memmove(v + 1, v, 28);
      v[4] += t;
      v[0] = t + u;
    }
    for (int i = 0; i < 8; i++) h[i] += v[i];
  }
}

#if defined __x86_64__
#include <cpuid.h>
#include <immintrin.h>

__attribute__((target("sha,sse4.1,ssse3"))) static void sha_quick(uint32_t h[8], const uint8_t *p, size_t blocks) {
  const __m128i swap = _mm_set_epi64x(0x0c0d0e0f08090a0b, 0x0405060700010203);
  __m128i t = _mm_shuffle_epi32(_mm_loadu_si128((const void *)h), 0xb1);
  __m128i u = _mm_shuffle_epi32(_mm_loadu_si128((const void *)(h + 4)), 0x1b);
  __m128i abef = _mm_alignr_epi8(t, u, 8), cdgh = _mm_blend_epi16(u, t, 0xf0); // the order that the instructions want
  for (; blocks; blocks--, p += 64) {
    __m128i a = abef, c = cdgh, w[4];
    for (int i = 0; i < 16; i++) {
      if (i < 4)
        w[i] = _mm_shuffle_epi8(_mm_loadu_si128((const void *)(p + 16 * i)), swap);
      else // the next four words, from the 16 before them
        w[i & 3] = _mm_sha256msg2_epu32(_mm_add_epi32(_mm_sha256msg1_epu32(w[i & 3], w[(i + 1) & 3]),
                                                      _mm_alignr_epi8(w[(i + 3) & 3], w[(i + 2) & 3], 4)),
                                        w[(i + 3) & 3]);
      __m128i k = _mm_add_epi32(w[i & 3], _mm_load_si128((const void *)(SHA_K + 4 * i)));
      c = _mm_sha256rnds2_epu32(c, a, k);
      a = _mm_sha256rnds2_epu32(a, c, _mm_shuffle_epi32(k, 0x0e));
    }
    abef = _mm_add_epi32(abef, a);
    cdgh = _mm_add_epi32(cdgh, c);
  }
  t = _mm_shuffle_epi32(abef, 0x1b);
  u = _mm_shuffle_epi32(cdgh, 0xb1);
  _mm_storeu_si128((void *)h, _mm_blend_epi16(t, u, 0xf0));
  _mm_storeu_si128((void *)(h + 4), _mm_alignr_epi8(u, t, 8));
}

static inline int sha_has_quick(void) {
  unsigned a, b = 0, c, d;
  return __get_cpuid_count(7, 0, &a, &b, &c, &d) && b >> 29 & 1;
}
#elif defined __aarch64__
#include <arm_neon.h>
#ifdef __linux__
#include <sys/auxv.h>
#endif

__attribute__((target("sha2"))) static void sha_quick(uint32_t h[8], const uint8_t *p, size_t blocks) {
  uint32x4_t abcd = vld1q_u32(h), efgh = vld1q_u32(h + 4);
  for (; blocks; blocks--, p += 64) {
    uint32x4_t a = abcd, e = efgh, w[4];
    for (int i = 0; i < 16; i++) {
      if (i < 4)
        w[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 16 * i)));
      else // the next four words, from the 16 before them
        w[i & 3] =
            vsha256su1q_u32(vsha256su0q_u32(w[i & 3], w[(i + 1) & 3]), w[(i + 2) & 3], w[(i + 3) & 3]);
      uint32x4_t k = vaddq_u32(w[i & 3], vld1q_u32(SHA_K + 4 * i)), was = a;
      a = vsha256hq_u32(a, e, k);
      e = vsha256h2q_u32(e, was, k);
    }
    abcd = vaddq_u32(abcd, a);
    efgh = vaddq_u32(efgh, e);
  }
  vst1q_u32(h, abcd);
  vst1q_u32(h + 4, efgh);
}

static inline int sha_has_quick(void) {
#ifdef __linux__
  return getauxval(AT_HWCAP) >> 6 & 1;
#else
  return 0;
#endif
}
#endif

static inline void sha_blocks(uint32_t h[8], const uint8_t *p, size_t blocks) {
  static int quick; // 0: not asked yet
  if (!quick) quick = sha_has_quick() ? 1 : -1;
  (quick > 0 ? sha_quick : sha_plain)(h, p, blocks);
}

static inline void sha_start(Sha *s) {
  *s = (Sha){.h = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19}};
}

static inline void sha_add(Sha *s, const void *data, size_t n) {
  const uint8_t *p = data;
  size_t have = s->bytes & 63;
  s->bytes += n;
  if (have) {
    size_t k = 64 - have < n ? 64 - have : n;
    memcpy(s->rest + have, p, k);
    p += k, n -= k;
    if (have + k < 64) return;
    sha_blocks(s->h, s->rest, 1);
  }
  sha_blocks(s->h, p, n / 64);
  if (n & 63) memcpy(s->rest, p + n / 64 * 64, n & 63);
}

static inline void sha_end(Sha *s, uint8_t out[32]) {
  size_t have = s->bytes & 63;
  uint64_t bits = __builtin_bswap64(s->bytes * 8);
  s->rest[have++] = 0x80;
  if (have > 56) {
    memset(s->rest + have, 0, 64 - have);
    sha_blocks(s->h, s->rest, 1);
    have = 0;
  }
  memset(s->rest + have, 0, 56 - have);
  memcpy(s->rest + 56, &bits, 8);
  sha_blocks(s->h, s->rest, 1);
  for (int i = 0; i < 8; i++) {
    uint32_t v = __builtin_bswap32(s->h[i]);
    memcpy(out + 4 * i, &v, 4);
  }
}
#endif

static inline void sha256(const void *p, size_t n, uint8_t out[32]) {
  Sha s;
  sha_start(&s);
  sha_add(&s, p, n);
  sha_end(&s, out);
}
