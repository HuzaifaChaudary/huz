// cpu.h - can this processor run huz and its programs? The compiler and the stub program (stub.c) ask before anything
// else. All 64-bit ARM processors can. Intel and AMD ones need what the level x86-64-v3 has: AVX2 and a few more, which
// came with Haswell (2013), Excavator (2015) and Zen (2017).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define OLD_CPU "huz: this processor is too old: huz programs need AVX2\n"

#ifdef __x86_64__
#ifdef __APPLE__
#ifdef HUZ_NO_HEADERS
#include "rt_darwin.h"
#else
#include <sys/sysctl.h>
#endif
#endif

__attribute__((target("arch=x86-64"), noinline, unused)) static bool cpu_is_enough(void) {
#ifdef __APPLE__ // Rosetta runs all of it, but does not say so
  int translated = 0;
  size_t size = sizeof translated;
  if (!sysctlbyname("sysctl.proc_translated", &translated, &size, NULL, 0) && translated) return true;
#endif
  uint32_t a = 0, b, c, d;
  __asm__("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
  if (a < 7) return false;
  a = 1;
  __asm__("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
  const uint32_t one = 1u << 12 | 1u << 22 | 1u << 27 | 1u << 28 | 1u << 29; // FMA, MOVBE, OSXSAVE, AVX, F16C
  if ((c & one) != one) return false;
  __asm__("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
  if ((a & 6) != 6) return false; // the system does not save the registers
  a = 7, c = 0;
  __asm__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
  const uint32_t seven = 1u << 3 | 1u << 5 | 1u << 8; // BMI1, AVX2, BMI2
  if ((b & seven) != seven) return false;
  a = 0x80000001;
  __asm__("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
  return c >> 5 & 1; // LZCNT
}

// Is this an AMD Zen 5? clang 18 does not know it yet and takes it for no processor in particular, so the compiler
// asks the processor itself (family 26).
static inline bool cpu_is_zen5(void) {
  uint32_t a = 0, b, c, d;
  __asm__("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
  if (b != 0x68747541 || d != 0x69746e65 || c != 0x444d4163) return false; // "AuthenticAMD"
  a = 1;
  __asm__("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
  return (a >> 8 & 15) + (a >> 20 & 255) == 26;
}
#else
static inline bool cpu_is_enough(void) { return true; }
static inline bool cpu_is_zen5(void) { return false; }
#endif
