// native_x64.h - part of native.c: the code that every x86-64 image contains, and how calls and addresses are filled in.
// Inside .macro there must be no positive constants like $160: Apple's assembler reads that as argument 1 and "60".
_Static_assert(offsetof(HuzCtx, bump) == 2312 && offsetof(HuzCtx, bump_end) == 2320, "used in the code below");
_Static_assert(RT_alloc * 8 == 16 && RT_grow * 8 == 40, "used in the code below");
extern const uint8_t shared[] __asm("_huz_image_code"), shared_new[] __asm("_huz_image_new");
extern const uint8_t shared_grow[] __asm("_huz_image_grow"), shared_end[] __asm("_huz_image_end");
__asm__(".text\n.p2align 4\n"
        ".macro huz_save\n" // everything a C function may change, except rax, rdx; rbp becomes the frame pointer
        "  pushq %rbp\n  movq %rsp, %rbp\n  andq $-16, %rsp\n  leaq -160(%rsp), %rsp\n"
        "  movq %rcx, (%rsp)\n  movq %rsi, 8(%rsp)\n  movq %rdi, 16(%rsp)\n  movq %r8, 24(%rsp)\n"
        "  movq %r9, 32(%rsp)\n  movq %r10, 40(%rsp)\n  movq %r11, 48(%rsp)\n"
        "  vmovsd %xmm0, 56(%rsp)\n  vmovsd %xmm1, 64(%rsp)\n  vmovsd %xmm2, 72(%rsp)\n  vmovsd %xmm3, 80(%rsp)\n"
        "  vmovsd %xmm4, 88(%rsp)\n  vmovsd %xmm5, 96(%rsp)\n  vmovsd %xmm6, 104(%rsp)\n  vmovsd %xmm7, 112(%rsp)\n"
        "  vmovsd %xmm8, 120(%rsp)\n  vmovsd %xmm9, 128(%rsp)\n  vmovsd %xmm10, 136(%rsp)\n  vmovsd %xmm11, 144(%rsp)\n"
        "  vmovsd %xmm12, 152(%rsp)\n"
        ".endm\n"
        ".macro huz_restore\n"
        "  movq (%rsp), %rcx\n  movq 8(%rsp), %rsi\n  movq 16(%rsp), %rdi\n  movq 24(%rsp), %r8\n"
        "  movq 32(%rsp), %r9\n  movq 40(%rsp), %r10\n  movq 48(%rsp), %r11\n"
        "  vmovsd 56(%rsp), %xmm0\n  vmovsd 64(%rsp), %xmm1\n  vmovsd 72(%rsp), %xmm2\n  vmovsd 80(%rsp), %xmm3\n"
        "  vmovsd 88(%rsp), %xmm4\n  vmovsd 96(%rsp), %xmm5\n  vmovsd 104(%rsp), %xmm6\n  vmovsd 112(%rsp), %xmm7\n"
        "  vmovsd 120(%rsp), %xmm8\n  vmovsd 128(%rsp), %xmm9\n  vmovsd 136(%rsp), %xmm10\n  vmovsd 144(%rsp), %xmm11\n"
        "  vmovsd 152(%rsp), %xmm12\n"
        "  movq %rbp, %rsp\n  popq %rbp\n  retq\n"
        ".endm\n"
        "_huz_image_code:\n" // enter(function, HuzCtx), called like any System V function: huz code changes r15
        "  pushq %r15\n  movq %rsi, %r15\n  callq *%rdi\n  popq %r15\n  retq\n"
        ".p2align 4\n"
        "_huz_image_new:\n" // rax = bytes; the free list is empty: cut the block from fresh memory
        "  movq %rax, %rdx\n  movq 2312(%r15), %rax\n  addq %rax, %rdx\n  cmpq 2320(%r15), %rdx\n  ja 1f\n"
        "  movq %rdx, 2312(%r15)\n  retq\n"
        "1: subq %rax, %rdx\n"
        "  huz_save\n"
        "  movq %rdx, %rdi\n  callq *16(%r15)\n"
        "  huz_restore\n"
        ".p2align 4\n"
        "_huz_image_grow:\n" // behind the return address: ptr, cap, len, element size; ptr and cap are replaced
        "  huz_save\n"
        "  movq 16(%rbp), %rdi\n  movq 24(%rbp), %rsi\n  movq 32(%rbp), %rdx\n  movq 40(%rbp), %rcx\n"
        "  callq *40(%r15)\n"
        "  movq %rax, 16(%rbp)\n  movq %rdx, 24(%rbp)\n"
        "  huz_restore\n"
        ".p2align 4\n"
        "_huz_image_end:\n");

enum { CALL_REACH = 0x7f000000 }; // bytes that a call reaches

// The 4 bytes at p, `at` bytes from the start of the image, are the distance of `to` from the byte behind them
static void patch_call(uint8_t *p, uint64_t at, uint64_t to) {
  uint32_t d = (uint32_t)(to - at - 4);
  memcpy(p, &d, 4);
}

static void patch_address(uint8_t *p, uint64_t at, uint64_t to) { patch_call(p, at, to); }
