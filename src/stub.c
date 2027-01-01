// stub.c - the program that every executable written by native.c starts as.
//
// It is this file plus rt.c, compiled once when huz itself is built and embedded in the huz binary.
// native.c copies it and adds the image: the generated code and data. exe_macho.h, exe_elf.h and
// exe_pe.h say how.
#include "cpu.h"
#include "rt.h"

// Start of the image. The numbers are byte offsets from here.
typedef struct {
  uint64_t enter, entry, data;
  uint64_t cfuns; // from data on: the list of functions of other libraries, or 0
} Image;

#ifdef __APPLE__ // the segment __HUZ
__attribute__((used, section("__HUZ,__image"), aligned(16384))) static const Image image = {0, 0, 0, 0};

static const Image *find_image(void) {
  const Image *im = &image;
  __asm__("" : "+r"(im)); // the values above are placeholders, do not fold them
  return im;
}
#elif defined _WIN32 // the last section
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

extern const IMAGE_DOS_HEADER __ImageBase; // the start of this program in memory

static const Image *find_image(void) {
  const char *base = (const char *)&__ImageBase;
  const IMAGE_NT_HEADERS64 *nt = (const void *)(base + __ImageBase.e_lfanew);
  return (const void *)(base + IMAGE_FIRST_SECTION(nt)[nt->FileHeader.NumberOfSections - 1].VirtualAddress);
}
#else // the last segment
#include <elf.h>

extern const Elf64_Ehdr __ehdr_start __attribute__((visibility("hidden"))); // the start of this program in memory

static const Image *find_image(void) {
  const Elf64_Phdr *ph = (const void *)((const char *)&__ehdr_start + __ehdr_start.e_phoff);
  uint64_t at = 0;
  for (int i = 0; i < __ehdr_start.e_phnum; i++)
    if (ph[i].p_type == PT_LOAD) at = ph[i].p_vaddr;
  return (const Image *)(uintptr_t)at;
}
#endif

#ifdef _WIN32
#define main sys_main // clang makes every main call a function of the C library first
int main(int argc, char **argv);
#endif

int main(int argc, char **argv) {
  if (!cpu_is_enough()) huz_rt_message(OLD_CPU);
  const Image *im = find_image();
  const char *base = (const char *)im;
  huz_rt_init(argc - 1, argv + 1, base + im->data);
#ifdef HUZ_CFUNS
  if (im->cfuns) huz_find_cfuns(base + im->data + im->cfuns);
#endif
  typedef HUZ_ABI void Enter(const void *, HuzCtx *);
  Enter *enter = (Enter *)(uintptr_t)(base + im->enter);
  enter(base + im->entry, &huz_ctx);
  huz_rt_flush();
#ifdef HUZ_CFUNS
  huz_rt_flush_c();
#endif
#ifdef HUZ_RT_DEBUG
  return huz_rt_leaks();
#endif
  return 0;
}
