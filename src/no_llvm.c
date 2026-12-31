// no_llvm.c - takes the place of llvm.c on Macs with an Intel processor, which the optimising back end does not support.
#include "backend.h"
#include <stdio.h>

uint64_t llvm_clang_id(void) { return 0; }

bool llvm_build(const IrModule *m, const char *path, const LlvmOptions *o, char *err, size_t errcap) {
  (void)m, (void)path, (void)o;
  snprintf(err, errcap, "-O is not available on Macs with an Intel processor; build without it");
  return false;
}
