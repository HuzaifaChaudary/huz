// stub.c - the program that every executable written by native.c starts as.
//
// It is this file plus rt.c, compiled once when huz itself is built and embedded in the huz binary.
// native.c copies it, replaces the __HUZ segment with the generated code and data, and signs it.
#include "rt.h"

// Start of the __HUZ segment. The numbers are byte offsets from here.
typedef struct {
  uint64_t enter, entry, data;
} Image;

__attribute__((used, section("__HUZ,__image"), aligned(16384))) static const Image image = {0, 0, 0};

int main(int argc, char **argv) {
  const Image *im = &image;
  __asm__("" : "+r"(im)); // the values above are placeholders, do not fold them
  const char *base = (const char *)im;
  huz_rt_init(argc - 1, argv + 1, base + im->data);
  void (*enter)(const void *, HuzCtx *) = (void (*)(const void *, HuzCtx *))(uintptr_t)(base + im->enter);
  enter(base + im->entry, &huz_ctx);
  huz_rt_flush();
  return 0;
}
