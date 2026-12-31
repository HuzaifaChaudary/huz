// no_llvm.c - takes the place of llvm.c where the optimising back end does not work yet.
#include "backend.h"
#include <stdio.h>

bool cache_folder(char *path, size_t cap) { // nothing is kept
  (void)path, (void)cap;
  return false;
}

bool llvm_build(const IrModule *m, const char *path, const LlvmOptions *o, char *err, size_t errcap) {
  (void)m, (void)path, (void)o;
  snprintf(err, errcap, "-O is not available for this processor yet; build without it");
  return false;
}
