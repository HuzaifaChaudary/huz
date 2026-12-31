// os.c - see os.h
#include "os.h"
#include "cpu.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void no_memory(void) {
  fputs("huz: out of memory\n", stderr);
  exit(1);
}

static void make_room(Bytes *b) { // to read into
  const size_t need = 1 << 16;
  if (b->cap - b->n >= need) return;
  b->cap = b->cap * 2 > b->n + need ? b->cap * 2 : b->n + need;
  if (!(b->p = realloc(b->p, b->cap))) no_memory();
}

#ifdef _WIN32
#include "os_win.h"
#else
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "os_unix.h"

void *os_pages(size_t n) {
  void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
  if (p == MAP_FAILED) no_memory();
  return p;
}

void *os_range(size_t most) { return os_pages(most); }
#endif

#ifdef __APPLE__
#include <libkern/OSCacheControl.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <sys/sysctl.h>

double now_ms(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }

uint32_t os_cores(void) {
  int n = 0;
  size_t z = sizeof n;
  return sysctlbyname("hw.logicalcpu", &n, &z, NULL, 0) || n < 1 ? 1 : (uint32_t)n;
}

uint64_t os_cpu(void) {
  uint32_t cpu = 0;
  size_t z = sizeof cpu;
  sysctlbyname("hw.cpufamily", &cpu, &z, NULL, 0);
  return cpu;
}

void *os_code_pages(size_t n) {
  void *p = mmap(NULL, n, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
  if (p == MAP_FAILED) return NULL;
  pthread_jit_write_protect_np(0);
  return p;
}

void os_code_ready(void *p, size_t n) {
  pthread_jit_write_protect_np(1);
  sys_icache_invalidate(p, n);
}

bool os_own_id(uint8_t id[16]) { // the UUID that the linker gave us
  const struct mach_header_64 *h = (const void *)_dyld_get_image_header(0);
  const uint8_t *p = (const uint8_t *)(h + 1);
  for (uint32_t i = 0; i < h->ncmds; i++, p += ((const struct load_command *)(const void *)p)->cmdsize)
    if (((const struct load_command *)(const void *)p)->cmd == LC_UUID) {
      memcpy(id, ((const struct uuid_command *)(const void *)p)->uuid, 16);
      return true;
    }
  return false;
}

#elif defined __linux__
#include "sha256.h"
#include <elf.h>
#include <sched.h>

double now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

uint32_t os_cores(void) { // those that this process may use: in a container often fewer than there are
  cpu_set_t set;
  int n = sched_getaffinity(0, sizeof set, &set) == 0 ? CPU_COUNT(&set) : (int)sysconf(_SC_NPROCESSORS_ONLN);
  return n < 1 ? 1 : (uint32_t)n;
}

uint64_t os_cpu(void) { // from the first paragraph of /proc/cpuinfo, without what changes from moment to moment
  char text[8192], *line = text;
  int fd = open("/proc/cpuinfo", O_RDONLY | O_CLOEXEC);
  ssize_t n = fd < 0 ? 0 : read(fd, text, sizeof text - 1);
  if (fd >= 0) close(fd);
  text[n > 0 ? n : 0] = 0;
  Sha s;
  sha_start(&s);
  static const char *const WHAT[] = {"model",    "cpu family",       "stepping", "vendor_id",   "flags",
                                     "CPU impl", "CPU architecture", "CPU part", "CPU variant", "Features"};
  for (char *end; (end = strchr(line, '\n')) && end != line; line = end + 1)
    for (size_t k = 0; k < sizeof WHAT / sizeof *WHAT; k++)
      if (!strncmp(line, WHAT[k], strlen(WHAT[k]))) {
        sha_add(&s, line, (size_t)(end - line));
        break;
      }
  uint8_t h[32];
  uint64_t v;
  sha_end(&s, h);
  memcpy(&v, h, 8);
  return v;
}

void *os_code_pages(size_t n) { // never writable and executable at the same time: some systems forbid that
  void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  return p == MAP_FAILED ? NULL : p;
}

void os_code_ready(void *p, size_t n) {
  if (mprotect(p, n, PROT_READ | PROT_EXEC)) {
    fputs("huz: this system does not allow programs to be run from memory; use huz build\n", stderr);
    exit(1);
  }
  __builtin___clear_cache((char *)p, (char *)p + n);
}

extern const Elf64_Ehdr __ehdr_start __attribute__((visibility("hidden"))); // the start of our own file in memory

bool os_own_id(uint8_t id[16]) {                                  // the build id that the linker gave us
  const char *start = (const char *)&__ehdr_start, *base = start; // of the addresses in the file
  const Elf64_Phdr *ph = (const void *)(start + __ehdr_start.e_phoff);
  for (int i = 0; i < __ehdr_start.e_phnum; i++)
    if (ph[i].p_type == PT_LOAD && ph[i].p_offset == 0) base = start - ph[i].p_vaddr;
  for (int i = 0; i < __ehdr_start.e_phnum; i++) {
    if (ph[i].p_type != PT_NOTE) continue;
    for (size_t at = 0; at + sizeof(Elf64_Nhdr) <= ph[i].p_memsz;) {
      const Elf64_Nhdr *n = (const void *)(base + ph[i].p_vaddr + at);
      const char *name = (const char *)(n + 1), *desc = name + ((n->n_namesz + 3) & ~3u);
      if (n->n_type == NT_GNU_BUILD_ID && n->n_namesz == 4 && !memcmp(name, "GNU", 4) && n->n_descsz >= 16) {
        memcpy(id, desc, 16);
        return true;
      }
      at += sizeof *n + ((n->n_namesz + 3) & ~3u) + ((n->n_descsz + 3) & ~3u);
    }
  }
  return false;
}
#endif

void os_start(void) {
  if (!cpu_is_enough()) {
    fputs(OLD_CPU, stderr);
    exit(1);
  }
  start();
}

bool cache_folder(char *path, size_t cap) {
  // The content will be run, so nobody else may be able to put something in there.
  return cache_place(path, cap) && private_folder(path);
}
