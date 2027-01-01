// rt_linked.c - the runtime as one object for another system than that of the compiler. linker.c puts it together with a
// program.
//
// Programs of `build -O` have a huz_main and call the runtime by name. Those of an instant build are one piece of
// machine code, `huz_image`, which finds the functions of the runtime in the table in huz_ctx: see native.c.
#define HUZ_LLVM_MAIN
#define HUZ_MORE
#include "rt.c"

#ifndef HUZ_CALLS_BY_NAME
#ifdef __aarch64__
#include "image_a64.h"
#elif defined __x86_64__
#include "image_x64.h"
#endif

typedef struct { // the same as Header in native.c
  uint64_t enter, entry, data;
} Image;

extern const Image huz_image;

__attribute__((weak)) void huz_main(void) { // linker.c takes this one only if there is no other
  const char *base = (const char *)&huz_image;
  typedef void Enter(const void *, HuzCtx *);
  ((Enter *)(uintptr_t)(base + huz_image.enter))(base + huz_image.entry, &huz_ctx);
}
#endif
