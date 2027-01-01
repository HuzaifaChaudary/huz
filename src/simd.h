// simd.h - vectors of 16 bytes, for the compiler and the runtime.
//
// The code is written with the names of arm64 (NEON). On x86-64 this file gives the names that are used here the
// same meaning, with instructions that every processor of level x86-64-v3 has (AVX2, 2013 and later). Where the two
// differ too much for that, there is a function of our own: nibbles, equal64, all_zero.
//
// Every other processor gets the same names on top of the vector types of clang, which makes single steps of them where
// there are no vectors: RISC-V, the small ARM processors, WebAssembly. Only the runtime is compiled for those.
#pragma once
#include "rt_c.h"

#if defined __aarch64__ && !defined HUZ_PLAIN_VECTORS // a switch for tests of what the other processors get
#include <arm_neon.h>
#define SIMD_NEON

// 4 bits for each byte of a mask whose bytes are 0 or 255
static inline uint64_t nibbles(uint8x16_t mask) {
  return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(mask), 4)), 0);
}

// Bit i is set if p[i] == c, for 64 bytes
static inline uint64_t equal64(const uint8_t *p, uint8_t c) {
  const uint8x16_t v = vdupq_n_u8(c), bit = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
  uint8x16_t a = vandq_u8(vceqq_u8(vld1q_u8(p), v), bit), b = vandq_u8(vceqq_u8(vld1q_u8(p + 16), v), bit);
  uint8x16_t d = vandq_u8(vceqq_u8(vld1q_u8(p + 32), v), bit), e = vandq_u8(vceqq_u8(vld1q_u8(p + 48), v), bit);
  uint8x16_t t = vpaddq_u8(vpaddq_u8(a, b), vpaddq_u8(d, e));
  return vgetq_lane_u64(vreinterpretq_u64_u8(vpaddq_u8(t, t)), 0);
}

static inline int all_zero(uint8x16_t v) { return vmaxvq_u32(vreinterpretq_u32_u8(v)) == 0; }

// a + the sums of four products each. Processors before ARMv8.2 (a Raspberry Pi 4) have no instruction for it.
static inline uint32x4_t dot4(uint32x4_t a, uint8x16_t b, uint8x16_t c) {
#ifdef __ARM_FEATURE_DOTPROD
  return vdotq_u32(a, b, c);
#else
  uint16x8_t low = vmull_u8(vget_low_u8(b), vget_low_u8(c)), high = vmull_high_u8(b, c);
  return vaddq_u32(a, vpaddq_u32(vpaddlq_u16(low), vpaddlq_u16(high)));
#endif
}

static inline uint32x2_t dot2(uint32x2_t a, uint8x8_t b, uint8x8_t c) {
#ifdef __ARM_FEATURE_DOTPROD
  return vdot_u32(a, b, c);
#else
  uint32x4_t s = vpaddlq_u16(vmull_u8(b, c));
  return vadd_u32(a, vpadd_u32(vget_low_u32(s), vget_high_u32(s)));
#endif
}

static inline uint8x16_t xor3(uint8x16_t a, uint8x16_t b, uint8x16_t c) {
#ifdef __ARM_FEATURE_SHA3
  return veor3q_u8(a, b, c);
#else
  return veorq_u8(veorq_u8(a, b), c);
#endif
}

#else
#ifdef __x86_64__
#ifdef HUZ_NO_HEADERS
#define __MM_MALLOC_H // clang's header would include one that asks for C's library
#endif
#include <immintrin.h>

#ifndef __AVX2__
#error "huz needs -march=x86-64-v3 or more"
#endif
#define V_(x) ((__m128i)(x))
#elif __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "huz runs on processors that store the lowest byte first"
#endif
#define SIMD static inline __attribute__((always_inline))

typedef uint8_t uint8x16_t __attribute__((vector_size(16)));
typedef uint16_t uint16x8_t __attribute__((vector_size(16)));
typedef uint32_t uint32x4_t __attribute__((vector_size(16)));
typedef uint64_t uint64x2_t __attribute__((vector_size(16)));
typedef int8_t int8x16_t __attribute__((vector_size(16)));
typedef uint8_t uint8x8_t __attribute__((vector_size(8)));
typedef uint32_t uint32x2_t __attribute__((vector_size(8)));
typedef int8_t int8x8_t __attribute__((vector_size(8)));
typedef uint64_t uint64x1_t __attribute__((vector_size(8)));

typedef struct {
  uint8x16_t val[2];
} uint8x16x2_t;

typedef struct {
  uint8x16_t val[4];
} uint8x16x4_t;

// ---------------------------------------------------------------- to and from memory, and other views of the same bits
#define V_LOAD(name, V, T)   \
  SIMD V name(const T *p) {  \
    V v;                     \
    memcpy(&v, p, sizeof v); \
    return v;                \
  }
V_LOAD(vld1q_u8, uint8x16_t, uint8_t)
V_LOAD(vld1q_s8, int8x16_t, int8_t)
V_LOAD(vld1q_u32, uint32x4_t, uint32_t)
V_LOAD(vld1_u8, uint8x8_t, uint8_t)
V_LOAD(vld1_s8, int8x8_t, int8_t)
V_LOAD(vld1q_u8_x4, uint8x16x4_t, uint8_t)
#undef V_LOAD

SIMD void vst1q_u8(uint8_t *p, uint8x16_t v) { memcpy(p, &v, 16); }

SIMD void vst1_u8(uint8_t *p, uint8x8_t v) { memcpy(p, &v, 8); }

#define vreinterpretq_u64_u8(v) ((uint64x2_t)(v))
#define vreinterpretq_u64_u32(v) ((uint64x2_t)(v))
#define vreinterpretq_u32_u8(v) ((uint32x4_t)(v))
#define vreinterpretq_u8_s8(v) ((uint8x16_t)(v))
#define vreinterpret_u32_u8(v) ((uint32x2_t)(v))
#define vreinterpret_u8_s8(v) ((uint8x8_t)(v))
#define vgetq_lane_u64(v, i) ((uint64_t)((uint64x2_t)(v))[i])
#define vreinterpret_u64_u8(v) ((uint64x1_t)(v))
#define vget_lane_u64(v, i) ((uint64_t)(v)[i])
#define vget_lane_u32(v, i) ((uint32_t)((uint32x2_t)(v))[i])

SIMD uint8x16_t vcombine_u8(uint8x8_t a, uint8x8_t b) {
  return __builtin_shufflevector(a, b, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
}

SIMD uint8x8_t vget_low_u8(uint8x16_t v) { return __builtin_shufflevector(v, v, 0, 1, 2, 3, 4, 5, 6, 7); }

SIMD uint32x2_t vget_low_u32(uint32x4_t v) { return __builtin_shufflevector(v, v, 0, 1); }

SIMD uint8x8_t vcreate_u8(uint64_t x) {
  uint8x8_t v;
  memcpy(&v, &x, 8);
  return v;
}

SIMD uint8x16_t vdupq_n_u8(uint8_t x) { return (uint8x16_t){x, x, x, x, x, x, x, x, x, x, x, x, x, x, x, x}; }

SIMD uint32x4_t vdupq_n_u32(uint32_t x) { return (uint32x4_t){x, x, x, x}; }

SIMD uint8x8_t vdup_n_u8(uint8_t x) { return vget_low_u8(vdupq_n_u8(x)); }

SIMD uint32x2_t vdup_n_u32(uint32_t x) { return (uint32x2_t){x, x}; }

// ---------------------------------------------------------------- lane by lane
SIMD uint8x16_t vandq_u8(uint8x16_t a, uint8x16_t b) { return a & b; }

SIMD uint8x16_t vorrq_u8(uint8x16_t a, uint8x16_t b) { return a | b; }

SIMD uint8x16_t veorq_u8(uint8x16_t a, uint8x16_t b) { return a ^ b; }

SIMD uint8x8_t veor_u8(uint8x8_t a, uint8x8_t b) { return a ^ b; }

SIMD uint8x16_t xor3(uint8x16_t a, uint8x16_t b, uint8x16_t c) { return a ^ b ^ c; }

SIMD uint8x16_t vbicq_u8(uint8x16_t a, uint8x16_t b) { return a & ~b; }

SIMD uint8x16_t vbslq_u8(uint8x16_t mask, uint8x16_t a, uint8x16_t b) { return b ^ ((a ^ b) & mask); }

SIMD uint8x16_t vaddq_u8(uint8x16_t a, uint8x16_t b) { return a + b; }

SIMD int8x16_t vaddq_s8(int8x16_t a, int8x16_t b) { return (int8x16_t)((uint8x16_t)a + (uint8x16_t)b); }

SIMD uint8x8_t vadd_u8(uint8x8_t a, uint8x8_t b) { return a + b; }

SIMD int8x8_t vadd_s8(int8x8_t a, int8x8_t b) { return (int8x8_t)((uint8x8_t)a + (uint8x8_t)b); }

SIMD uint8x16_t vsubq_u8(uint8x16_t a, uint8x16_t b) { return a - b; }

SIMD uint8x16_t vmulq_u8(uint8x16_t a, uint8x16_t b) { return a * b; }

SIMD uint16x8_t vmulq_u16(uint16x8_t a, uint16x8_t b) { return a * b; }

SIMD uint32x4_t vmulq_u32(uint32x4_t a, uint32x4_t b) { return a * b; }

SIMD uint32x2_t vmul_u32(uint32x2_t a, uint32x2_t b) { return a * b; }

SIMD uint32x4_t vmlaq_u32(uint32x4_t a, uint32x4_t b, uint32x4_t c) { return a + b * c; }

SIMD uint32x2_t vmla_u32(uint32x2_t a, uint32x2_t b, uint32x2_t c) { return a + b * c; }

SIMD uint8x16_t vceqq_u8(uint8x16_t a, uint8x16_t b) { return (uint8x16_t)(a == b); }

SIMD uint8x16_t vcltq_u8(uint8x16_t a, uint8x16_t b) { return (uint8x16_t)(a < b); }

SIMD uint8x16_t vcleq_u8(uint8x16_t a, uint8x16_t b) { return (uint8x16_t)(a <= b); }

SIMD uint8x16_t vcgeq_u8(uint8x16_t a, uint8x16_t b) { return (uint8x16_t)(a >= b); }

SIMD uint8x8_t vcgt_u8(uint8x8_t a, uint8x8_t b) { return (uint8x8_t)(a > b); }

SIMD uint8x16_t vtstq_u8(uint8x16_t a, uint8x16_t b) { return (uint8x16_t)((a & b) != 0); }

#define vshrq_n_u8(v, n) ((uint8x16_t)((uint8x16_t)(v) >> (uint8_t)(n)))
#define vshlq_n_u8(v, n) ((uint8x16_t)((uint8x16_t)(v) << (uint8_t)(n)))
#define vshrq_n_u32(v, n) ((uint32x4_t)(v) >> (uint32_t)(n))
#define vshr_n_u32(v, n) ((uint32x2_t)(v) >> (uint32_t)(n))
#define vsriq_n_u8(a, b, n) (((a) & (uint8_t)~(0xff >> (n))) | vshrq_n_u8(b, n)) // the upper n bits of a stay
#define vsliq_n_u8(a, b, n) (((a) & (uint8_t)~(0xff << (n))) | vshlq_n_u8(b, n)) // the lower n bits of a stay

// ---------------------------------------------------------------- lanes that meet each other
SIMD uint8x16_t vzip1q_u8(uint8x16_t a, uint8x16_t b) {
  return __builtin_shufflevector(a, b, 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23);
}

SIMD uint8x16_t vzip2q_u8(uint8x16_t a, uint8x16_t b) {
  return __builtin_shufflevector(a, b, 8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31);
}

SIMD uint8x16_t vuzp1q_u8(uint8x16_t a, uint8x16_t b) {
  return __builtin_shufflevector(a, b, 0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30);
}

SIMD uint8x16_t vuzp2q_u8(uint8x16_t a, uint8x16_t b) {
  return __builtin_shufflevector(a, b, 1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23, 25, 27, 29, 31);
}

#define vextq_u8(a, b, n)                                                                                           \
  __builtin_shufflevector(a, b, (n), (n) + 1, (n) + 2, (n) + 3, (n) + 4, (n) + 5, (n) + 6, (n) + 7, (n) + 8, (n) + 9, \
                          (n) + 10, (n) + 11, (n) + 12, (n) + 13, (n) + 14, (n) + 15)

SIMD uint8x16_t vpmaxq_u8(uint8x16_t a, uint8x16_t b) {
  return __builtin_elementwise_max(vuzp1q_u8(a, b), vuzp2q_u8(a, b));
}

SIMD uint32x4_t vpaddq_u32(uint32x4_t a, uint32x4_t b) {
#ifdef __x86_64__
  return (uint32x4_t)_mm_hadd_epi32(V_(a), V_(b));
#else
  return __builtin_shufflevector(a, b, 0, 2, 4, 6) + __builtin_shufflevector(a, b, 1, 3, 5, 7);
#endif
}

SIMD uint32x2_t vpadd_u32(uint32x2_t a, uint32x2_t b) { return (uint32x2_t){a[0] + a[1], b[0] + b[1]}; }

// Sums of neighbours, twice as wide
SIMD uint16x8_t vpaddlq_u8(uint8x16_t v) {
#ifdef __x86_64__
  return (uint16x8_t)_mm_maddubs_epi16(V_(v), _mm_set1_epi8(1));
#else
  return ((uint16x8_t)v & 0xff) + ((uint16x8_t)v >> 8);
#endif
}

SIMD uint32x4_t vpaddlq_u16(uint16x8_t v) { return ((uint32x4_t)v & 0xffff) + ((uint32x4_t)v >> 16); }

SIMD uint64x2_t vpaddlq_u32(uint32x4_t v) { return ((uint64x2_t)v & 0xffffffff) + ((uint64x2_t)v >> 32); }

// a + the sums of four products. The bytes of c are digits, or at least below 128, and the sums fit 15 bits.
SIMD uint32x4_t dot4(uint32x4_t a, uint8x16_t c, uint8x16_t b) {
#ifdef __x86_64__
  return a + (uint32x4_t)_mm_madd_epi16(_mm_maddubs_epi16(V_(b), V_(c)), _mm_set1_epi16(1));
#else
  return a + vpaddlq_u16(((uint16x8_t)b & 0xff) * ((uint16x8_t)c & 0xff) + ((uint16x8_t)b >> 8) * ((uint16x8_t)c >> 8));
#endif
}

SIMD uint32x2_t dot2(uint32x2_t a, uint8x8_t c, uint8x8_t b) {
  return a + vget_low_u32(dot4((uint32x4_t){0}, vcombine_u8(c, (uint8x8_t){0}), vcombine_u8(b, (uint8x8_t){0})));
}

SIMD uint8_t vmaxvq_u8(uint8x16_t v) { return __builtin_reduce_max(v); }

SIMD uint8_t vminvq_u8(uint8x16_t v) { return __builtin_reduce_min(v); }

// The bytes of a table at the places idx; 0 for places behind its end
SIMD uint8x16_t vqtbl1q_u8(uint8x16_t t, uint8x16_t idx) {
#ifdef __x86_64__ // adding 0x70 sets the top bit from 16 on
  return (uint8x16_t)_mm_shuffle_epi8(V_(t), _mm_adds_epu8(V_(idx), _mm_set1_epi8(0x70)));
#elif defined __wasm_simd128__
  return (uint8x16_t)__builtin_wasm_swizzle_i8x16((int8x16_t)t, (int8x16_t)idx);
#else
  uint8x16_t v;
  for (int i = 0; i < 16; i++) v[i] = idx[i] < 16 ? t[idx[i] & 15] : 0;
  return v;
#endif
}

SIMD uint8x16_t vqtbl2q_u8(uint8x16x2_t t, uint8x16_t idx) {
  return vqtbl1q_u8(t.val[0], idx) | vqtbl1q_u8(t.val[1], idx - (uint8_t)16);
}

SIMD uint8x16_t vqtbl4q_u8(uint8x16x4_t t, uint8x16_t idx) {
  return vqtbl1q_u8(t.val[0], idx) | vqtbl1q_u8(t.val[1], idx - (uint8_t)16) | vqtbl1q_u8(t.val[2], idx - (uint8_t)32) |
         vqtbl1q_u8(t.val[3], idx - (uint8_t)48);
}

SIMD uint8x8_t vqtbl2_u8(uint8x16x2_t t, uint8x8_t idx) {
  return vget_low_u8(vqtbl2q_u8(t, vcombine_u8(idx, (uint8x8_t){0})));
}

// ---------------------------------------------------------------- our own
#ifdef __x86_64__
SIMD uint64_t nibbles(uint8x16_t mask) { // 4 bits for each byte of a mask whose bytes are 0 or 255
  __m128i x = _mm_and_si128(_mm_srli_epi16(V_(mask), 4), _mm_set1_epi16(255));
  return (uint64_t)_mm_cvtsi128_si64(_mm_packus_epi16(x, x));
}

SIMD uint64_t equal64(const uint8_t *p, uint8_t c) { // bit i is set if p[i] == c, for 64 bytes
  const __m256i v = _mm256_set1_epi8((char)c);
  uint32_t a = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(_mm256_loadu_si256((const void *)p), v));
  uint32_t b = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(_mm256_loadu_si256((const void *)(p + 32)), v));
  return a | (uint64_t)b << 32;
}

SIMD int all_zero(uint8x16_t v) { return _mm_testz_si128(V_(v), V_(v)); }
#else
SIMD uint64_t nibbles(uint8x16_t mask) {
#ifdef __wasm_simd128__
  const uint8x16_t v = (uint8x16_t)((uint16x8_t)mask >> 4);
  return vgetq_lane_u64(vuzp1q_u8(v, v), 0);
#else
  uint64_t half[2];
  for (int i = 0; i < 2; i++) { // 8 bytes become 32 bits
    uint64_t x = vgetq_lane_u64(mask, i) & 0x0f0f0f0f0f0f0f0fu;
    x = (x | x >> 4) & 0x00ff00ff00ff00ffu;
    x = (x | x >> 8) & 0x0000ffff0000ffffu;
    half[i] = (x | x >> 16) & 0xffffffffu;
  }
  return half[0] | half[1] << 32;
#endif
}

SIMD uint64_t equal64(const uint8_t *p, uint8_t c) {
  const uint64_t low = 0x7f7f7f7f7f7f7f7fu, v = 0x0101010101010101u * c;
  uint64_t bits = 0;
  for (int i = 0; i < 64; i += 8) { // the top bit of each byte that is equal, then these eight side by side
    uint64_t x;
    memcpy(&x, p + i, 8);
    x ^= v;
    x = ~(((x & low) + low) | x | low);
    bits |= (x >> 7) * 0x0102040810204080u >> 56 << i;
  }
  return bits;
}

SIMD int all_zero(uint8x16_t v) { return !(vgetq_lane_u64(v, 0) | vgetq_lane_u64(v, 1)); }
#endif
#endif
