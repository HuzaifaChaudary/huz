// rt_c.h - part of the runtime: the few functions of C's library that it calls.
//
// Programs without a C library (HUZ_NO_LIBC) have them in rt_mem.h. Those are compiled without any header of the system,
// because huz makes programs for other systems than its own, and their headers are not there: what the runtime wants to
// know about a system has to be written down in files like rt_linux.h.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#if defined HUZ_NO_LIBC || defined HUZ_BARE
#define HUZ_NO_HEADERS
#endif

#ifdef HUZ_NO_HEADERS
void *memcpy(void *restrict to, const void *restrict from, size_t n);
void *memmove(void *to, const void *from, size_t n);
void *memset(void *to, int c, size_t n);
int memcmp(const void *x, const void *y, size_t n);
void *memchr(const void *x, int c, size_t n);
size_t strlen(const char *s);
#else
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#endif
