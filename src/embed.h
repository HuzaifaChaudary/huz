// embed.h - EMBED(name, file) puts a file into the program that is being compiled: name[] up to name_end[].
#pragma once
#include <stdint.h>

#define EMBED_TEXT(x) EMBED_TEXT_(x)
#define EMBED_TEXT_(x) #x
#define EMBED_NAME(name) EMBED_TEXT(__USER_LABEL_PREFIX__) #name
#ifdef __APPLE__
#define EMBED_SECTION ".section __TEXT,__const\n"
#elif defined __linux__
#define EMBED_SECTION ".section .rodata\n"
#else
#define EMBED_SECTION ".section .rdata,\"dr\"\n"
#endif
#define EMBED(name, file)                                                                                             \
  __asm__(EMBED_SECTION                                                                                               \
          ".p2align 4\n.globl " EMBED_NAME(name) "\n" EMBED_NAME(name) ":\n.incbin \"" file "\"\n.globl " EMBED_NAME( \
              name##_end) "\n" EMBED_NAME(name##_end) ":\n.byte 0\n.text\n");                                         \
  extern const uint8_t name[], name##_end[]
