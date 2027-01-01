// native_a64.h - part of native.c: how calls and addresses are filled in on arm64.
enum { A64_REACH = 1 << 27 }; // bytes that a bl instruction reaches

// The instruction at p, `at` bytes from the start of the image, calls what lies at `to`
static inline void a64_call(uint8_t *p, uint64_t at, uint64_t to) {
  uint32_t x;
  memcpy(&x, p, 4);
  x |= (uint32_t)((to - at) >> 2) & 0x3ffffff;
  memcpy(p, &x, 4);
}

// The adrp and add at p make the address of `to`
static inline void a64_address(uint8_t *p, uint64_t at, uint64_t to) {
  uint32_t x[2], pages = (uint32_t)((to >> 12) - (at >> 12));
  memcpy(x, p, 8);
  x[0] |= (pages & 3) << 29 | (pages >> 2 & 0x7ffff) << 5;
  x[1] |= (uint32_t)(to & 4095) << 10;
  memcpy(p, x, 8);
}
