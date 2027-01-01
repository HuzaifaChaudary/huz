// native_a64.h - part of native.c: the code that every arm64 image contains, and how calls and addresses are filled in.
_Static_assert(offsetof(HuzCtx, bump) == 2312 && offsetof(HuzCtx, bump_end) == 2320, "used in the code below");
_Static_assert(RT_alloc * 8 == 16 && RT_grow * 8 == 40, "used in the code below");
extern const uint8_t shared[] __asm("_huz_image_code"), shared_new[] __asm("_huz_image_new");
extern const uint8_t shared_grow[] __asm("_huz_image_grow"), shared_end[] __asm("_huz_image_end");
__asm__(
    ".text\n.p2align 4\n"
    ".macro huz_save\n" // everything a C function may change, except x16, x17
    "  stp x29, x30, [sp, #-336]!\n  mov x29, sp\n"
    "  stp x0, x1, [sp, #16]\n  stp x2, x3, [sp, #32]\n  stp x4, x5, [sp, #48]\n  stp x6, x7, [sp, #64]\n"
    "  stp x8, x9, [sp, #80]\n  stp x10, x11, [sp, #96]\n  stp x12, x13, [sp, #112]\n  stp x14, x15, [sp, #128]\n"
    "  stp d0, d1, [sp, #144]\n  stp d2, d3, [sp, #160]\n  stp d4, d5, [sp, #176]\n  stp d6, d7, [sp, #192]\n"
    "  stp d16, d17, [sp, #208]\n  stp d18, d19, [sp, #224]\n  stp d20, d21, [sp, #240]\n  stp d22, d23, [sp, #256]\n"
    "  stp d24, d25, [sp, #272]\n  stp d26, d27, [sp, #288]\n  stp d28, d29, [sp, #304]\n  stp d30, d31, [sp, #320]\n"
    ".endmacro\n"
    ".macro huz_restore\n"
    "  ldp x0, x1, [sp, #16]\n  ldp x2, x3, [sp, #32]\n  ldp x4, x5, [sp, #48]\n  ldp x6, x7, [sp, #64]\n"
    "  ldp x8, x9, [sp, #80]\n  ldp x10, x11, [sp, #96]\n  ldp x12, x13, [sp, #112]\n  ldp x14, x15, [sp, #128]\n"
    "  ldp d0, d1, [sp, #144]\n  ldp d2, d3, [sp, #160]\n  ldp d4, d5, [sp, #176]\n  ldp d6, d7, [sp, #192]\n"
    "  ldp d16, d17, [sp, #208]\n  ldp d18, d19, [sp, #224]\n  ldp d20, d21, [sp, #240]\n  ldp d22, d23, [sp, #256]\n"
    "  ldp d24, d25, [sp, #272]\n  ldp d26, d27, [sp, #288]\n  ldp d28, d29, [sp, #304]\n  ldp d30, d31, [sp, #320]\n"
    "  ldp x29, x30, [sp], #336\n  ret\n"
    ".endmacro\n"
    "_huz_image_code:\n" // enter(function, HuzCtx): huz code keeps every register C wants kept but x28
    "  stp x29, x30, [sp, #-32]!\n  str x28, [sp, #16]\n  mov x29, sp\n"
    "  mov x28, x1\n  blr x0\n"
    "  ldr x28, [sp, #16]\n  ldp x29, x30, [sp], #32\n  ret\n"
    ".p2align 4\n"
    "_huz_image_new:\n" // x16 = bytes; the free list is empty: cut the block from fresh memory
    "  str x0, [sp, #-16]!\n"
    "  ldr x17, [x28, #2312]\n  ldr x0, [x28, #2320]\n"
    "  add x16, x17, x16\n  cmp x16, x0\n  ldr x0, [sp], #16\n  b.hi 1f\n"
    "  str x16, [x28, #2312]\n  mov x16, x17\n  ret\n"
    "1: sub x16, x16, x17\n"
    "  huz_save\n"
    "  mov x0, x16\n  ldr x16, [x28, #16]\n  blr x16\n  mov x16, x0\n"
    "  huz_restore\n"
    ".p2align 4\n"
    "_huz_image_grow:\n" // [sp] = ptr, cap, len, element size; ptr and cap are replaced
    "  huz_save\n"
    "  ldp x0, x1, [sp, #336]\n  ldp x2, x3, [sp, #352]\n  ldr x16, [x28, #40]\n  blr x16\n"
    "  stp x0, x1, [sp, #336]\n"
    "  huz_restore\n"
    ".p2align 4\n"
    "_huz_image_end:\n");

enum { CALL_REACH = 1 << 27 }; // bytes that a bl instruction reaches

// The instruction at p, `at` bytes from the start of the image, calls what lies at `to`
static void patch_call(uint8_t *p, uint64_t at, uint64_t to) {
  uint32_t x;
  memcpy(&x, p, 4);
  x |= (uint32_t)((to - at) >> 2) & 0x3ffffff;
  memcpy(p, &x, 4);
}

// The adrp and add at p make the address of `to`
static void patch_address(uint8_t *p, uint64_t at, uint64_t to) {
  uint32_t x[2], pages = (uint32_t)((to >> 12) - (at >> 12));
  memcpy(x, p, 8);
  x[0] |= (pages & 3) << 29 | (pages >> 2 & 0x7ffff) << 5;
  x[1] |= (uint32_t)(to & 4095) << 10;
  memcpy(p, x, 8);
}
