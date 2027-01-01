// native_x64.h - part of native.c: how calls and addresses are filled in on x86-64.
enum { X64_REACH = 0x7f000000 }; // bytes that a call reaches

// The 4 bytes at p, `at` bytes from the start of the image, are the distance of `to` from the byte behind them
static inline void x64_call(uint8_t *p, uint64_t at, uint64_t to) {
  uint32_t d = (uint32_t)(to - at - 4);
  memcpy(p, &d, 4);
}

static inline void x64_address(uint8_t *p, uint64_t at, uint64_t to) { x64_call(p, at, to); }
