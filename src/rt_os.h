// rt_os.h - part of rt.c: the few things that a huz program asks of the operating system.
//
//   sys_write, sys_read      as in C: how many bytes, 0 at the end, less than 0 for an error
//   sys_open, sys_create     a file to read, with its size (0 if that is not known), or to write; less than 0 for an error
//   sys_close                false if what was written could not be stored
//   sys_pages, sys_unpages   memory full of zeros that costs nothing until it is touched. NULL if there is none
//   sys_commit               has to come before the first touch, or false: there is not enough. Only Windows cares
//   sys_clock                nanoseconds since some moment in the past
//   sys_exit
//   sys_on_fault             calls the function after a stack overflow or an access to memory that is not there
//
// On Linux programs talk to the kernel directly, on Windows to kernel32.dll. Neither contains a C library
// (HUZ_NO_LIBC). The compiler itself, which runs the same code for `huz run`, uses one.
#ifdef _WIN32
#include "rt_win.h"
#elif defined HUZ_NO_LIBC
#ifndef __linux__
#error "not for this system"
#endif
#include <asm/unistd.h>
#include <fcntl.h>
#include <sys/mman.h>

static inline int64_t kernel(int64_t nr, int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f) {
#ifdef __aarch64__
  register int64_t x8 __asm__("x8") = nr, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c;
  register int64_t x3 __asm__("x3") = d, x4 __asm__("x4") = e, x5 __asm__("x5") = f;
  __asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory", "cc");
  return x0;
#else
  register int64_t r10 __asm__("r10") = d, r8 __asm__("r8") = e, r9 __asm__("r9") = f;
  __asm__ volatile("syscall"
                   : "+a"(nr)
                   : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory", "cc");
  return nr;
#endif
}

#define INTERRUPTED (-4) // EINTR: a signal came first

static int64_t sys_write(int fd, const char *p, int64_t n) {
  int64_t k;
  while ((k = kernel(__NR_write, fd, (int64_t)p, n, 0, 0, 0)) == INTERRUPTED) {
  }
  return k;
}

static int64_t sys_read(int fd, char *p, int64_t n) {
  int64_t k;
  while ((k = kernel(__NR_read, fd, (int64_t)p, n, 0, 0, 0)) == INTERRUPTED) {
  }
  return k;
}

static int sys_close(int fd) { return kernel(__NR_close, fd, 0, 0, 0, 0, 0) >= 0; }

static int sys_open(const char *path, int64_t *size) {
  int fd = (int)kernel(__NR_openat, AT_FDCWD, (int64_t)path, O_RDONLY | O_CLOEXEC, 0, 0, 0);
  if (fd < 0) return fd;
  uint32_t st[64]; // struct stat of the kernel
#ifdef __aarch64__
  const int mode = 4;
#else
  const int mode = 6;
#endif
  if (kernel(__NR_fstat, fd, (int64_t)st, 0, 0, 0, 0) < 0 || (st[mode] & 0170000) == 0040000) // a folder
    return sys_close(fd), -1;
  memcpy(size, st + 12, 8);
  return fd;
}

static int sys_create(const char *path) {
  return (int)kernel(__NR_openat, AT_FDCWD, (int64_t)path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666, 0, 0);
}

__attribute__((unused)) static void *sys_pages(size_t n) {
  int64_t p =
      kernel(__NR_mmap, 0, (int64_t)n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (p < 0 && p > -4096) return NULL;
  // Pages of 2 MB instead of 4 KB: the processor finds them without a detour, and there are fewer to ask for. Most
  // systems give them only to programs that want them. Whether it works out does not matter.
  if (n >= 4 << 20) kernel(__NR_madvise, p, (int64_t)n, MADV_HUGEPAGE, 0, 0, 0);
  return (void *)p;
}

__attribute__((unused)) static inline bool sys_commit(void *p, size_t n) { return (void)p, (void)n, true; }

__attribute__((unused)) static void sys_unpages(void *p, size_t n) {
  kernel(__NR_munmap, (int64_t)p, (int64_t)n, 0, 0, 0, 0);
}

static int64_t sys_clock(void) {
  int64_t t[2];                                          // seconds, nanoseconds
  kernel(__NR_clock_gettime, 1, (int64_t)t, 0, 0, 0, 0); // CLOCK_MONOTONIC
  return t[0] * 1000000000 + t[1];
}

static _Noreturn void sys_exit(int code) {
  for (;;) kernel(__NR_exit_group, code, 0, 0, 0, 0, 0);
}

static void sys_on_fault(void (*handler)(void)) {
  static char alt[65536]; // the normal stack may be full

  const struct {
    void *at;
    int flags;
    size_t size;
  } stack = {alt, 0, sizeof alt};

  struct {
    void (*handler)(void);
    unsigned long flags;
    void (*restorer)(void); // where a handler returns to. Ours never does, but on x86-64 there has to be one
    uint64_t mask;
  } sa = {.handler = handler, .flags = 0x08000000, .restorer = handler}; // SA_ONSTACK
#ifdef __x86_64__
  sa.flags |= 0x04000000; // SA_RESTORER
#endif
  kernel(__NR_sigaltstack, (int64_t)&stack, 0, 0, 0, 0, 0);
  kernel(__NR_rt_sigaction, 11, (int64_t)&sa, 0, 8, 0, 0); // SIGSEGV
  kernel(__NR_rt_sigaction, 7, (int64_t)&sa, 0, 8, 0, 0);  // SIGBUS
}

// The kernel starts a program here: the stack holds the number of arguments, then their addresses.
int main(int argc, char **argv);

#ifdef HUZ_MORE
// Functions of the C library of the system. Programs that call functions of other libraries ask for them (exe_libc.h),
// and they are here before the program starts. In all others this stays empty.
typedef struct {
  int (*start)(int (*main)(int, char **), int, char **, void *, void *, void *end, void *stack);
  void *(*open)(const char *path, int how);
  void *(*find)(void *library, const char *name);
  char *(*why)(void);
} HuzLibc;

HuzLibc huz_libc;

// end: what the dynamic linker wants to do at the end, if there is one
__attribute__((used)) static _Noreturn void start(int64_t *sp, void *end) {
  if (huz_libc.start) huz_libc.start(main, (int)sp[0], (char **)(sp + 1), NULL, NULL, end, sp);
  sys_exit(main((int)sp[0], (char **)(sp + 1)));
}
#ifdef __aarch64__
__asm__(".text\n.globl _start\n.type _start, %function\n_start:\n  mov x29, #0\n  mov x30, #0\n  mov x1, x0\n"
        "  mov x0, sp\n  b start\n");
#else
__asm__(".text\n.globl _start\n.type _start, @function\n_start:\n  xor %ebp, %ebp\n  mov %rsp, %rdi\n"
        "  mov %rdx, %rsi\n  and $-16, %rsp\n  call start\n");
#endif
#else
__attribute__((used)) static _Noreturn void start(int64_t *sp) { sys_exit(main((int)sp[0], (char **)(sp + 1))); }
#ifdef __aarch64__
__asm__(
    ".text\n.globl _start\n.type _start, %function\n_start:\n  mov x29, #0\n  mov x30, #0\n  mov x0, sp\n  b start\n");
#else
__asm__(".text\n.globl _start\n.type _start, @function\n_start:\n  xor %ebp, %ebp\n  mov %rsp, %rdi\n  and $-16, %rsp\n"
        "  call start\n");
#endif
#endif

#else // with a C library
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int64_t sys_write(int fd, const char *p, int64_t n) {
  ssize_t k;
  while ((k = write(fd, p, (size_t)n)) < 0 && errno == EINTR) {
  }
  return k;
}

static int64_t sys_read(int fd, char *p, int64_t n) {
  ssize_t k;
  while ((k = read(fd, p, (size_t)n)) < 0 && errno == EINTR) {
  }
  return k;
}

static int sys_close(int fd) { return close(fd) == 0; }

static int sys_open(const char *path, int64_t *size) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  struct stat st;
  if (fd < 0) return fd;
  if (fstat(fd, &st) || S_ISDIR(st.st_mode)) return sys_close(fd), -1;
  *size = st.st_size;
  return fd;
}

static int sys_create(const char *path) { return open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666); }

__attribute__((unused)) static void *sys_pages(size_t n) {
  void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
  return p == MAP_FAILED ? NULL : p;
}

__attribute__((unused)) static inline bool sys_commit(void *p, size_t n) { return (void)p, (void)n, true; }

__attribute__((unused)) static void sys_unpages(void *p, size_t n) { munmap(p, n); }

static int64_t sys_clock(void) {
#ifdef __APPLE__
  return (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#else
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000000000ll + t.tv_nsec;
#endif
}

static _Noreturn void sys_exit(int code) { _exit(code); }

static void sys_on_fault(void (*handler)(void)) {
  static char alt[32768]; // the normal stack may be full
  const stack_t ss = {.ss_sp = alt, .ss_size = sizeof alt};
  const struct sigaction sa = {.sa_handler = (void (*)(int))(void *)handler, .sa_flags = SA_ONSTACK};
  sigaltstack(&ss, NULL);
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGBUS, &sa, NULL);
}
#endif
