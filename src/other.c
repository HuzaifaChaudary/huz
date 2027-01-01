// other.c - the instant back end for the processor that this compiler does not run on: for `huz build --target`. In here
// its functions have other names, see backend.h.
#define HUZ_OTHER
#ifdef __aarch64__
#include "x64.c"
#else
#include "a64.c"
#endif
