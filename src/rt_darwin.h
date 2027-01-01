// rt_darwin.h - part of rt_os.h: what the runtime wants from libSystem, the library of macOS, for programs that are built
// on another system. On a Mac its own headers say the same; tests/numbers.py compares them.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef long ssize_t;
typedef long long off_t;

enum { O_RDONLY = 0, O_WRONLY = 1, O_RDWR = 2, O_APPEND = 8, O_CREAT = 0x200, O_TRUNC = 0x400, O_CLOEXEC = 0x1000000 };

enum { PROT_READ = 1, PROT_WRITE = 2 };

enum { MAP_PRIVATE = 2, MAP_NORESERVE = 0x40, MAP_ANON = 0x1000 };

#define MAP_FAILED ((void *)-1)

enum { EINTR = 4, SIGBUS = 10, SIGSEGV = 11, SA_ONSTACK = 1 };

typedef enum { CLOCK_REALTIME = 0, CLOCK_UPTIME_RAW = 8 } clockid_t;

struct timespec {
  long tv_sec, tv_nsec;
};

struct stat {
  int32_t st_dev;
  uint16_t st_mode, st_nlink;
  uint64_t st_ino;
  uint32_t st_uid, st_gid;
  int32_t st_rdev;
  struct timespec st_atimespec, st_mtimespec, st_ctimespec, st_birthtimespec;
  int64_t st_size, st_blocks;
  int32_t st_blksize;
  uint32_t st_flags, st_gen;
  int32_t st_lspare;
  int64_t st_qspare[2];
};

#define S_ISDIR(mode) (((mode) & 0170000) == 0040000)

struct sigaction {
  void (*sa_handler)(int);
  uint32_t sa_mask;
  int sa_flags;
};

typedef struct {
  void *ss_sp;
  size_t ss_size;
  int ss_flags;
} stack_t;

int *__error(void);
#define errno (*__error())

ssize_t read(int fd, void *p, size_t n);
ssize_t write(int fd, const void *p, size_t n);
int close(int fd);
#ifdef __x86_64__ // there was an older struct stat on Intel's processors
int fstat(int fd, struct stat *st) __asm__("fstat$INODE64");
#else
int fstat(int fd, struct stat *st);
#endif
void *mmap(void *p, size_t n, int rights, int flags, int fd, off_t at);
int munmap(void *p, size_t n);
int sigaltstack(const stack_t *stack, stack_t *old);
int sigaction(int signal, const struct sigaction *action, struct sigaction *old);
unsigned long long clock_gettime_nsec_np(clockid_t clock);
int clock_gettime(clockid_t clock, struct timespec *t);
int sysctlbyname(const char *name, void *value, size_t *size, void *new_value, size_t new_size);
_Noreturn void _exit(int code);
#ifdef HUZ_RT_DEBUG
void *malloc(size_t n);
void free(void *p);
#endif

// open(path, flags, mode): on Apple's processors the arguments behind the dots of a prototype go onto the stack, and
// clang for other systems does not know that. They get there as the ninth argument and the following ones.
#ifdef __aarch64__
int open_stack(const char *path, long flags, long, long, long, long, long, long, long mode) __asm__("open");
#define OPEN(path, flags, mode, ...) open_stack(path, flags, 0, 0, 0, 0, 0, 0, mode)
#else
int open(const char *path, int flags, ...);
#define OPEN(path, flags, mode, ...) open(path, flags, mode)
#endif
#define open(path, ...) OPEN(path, __VA_ARGS__, 0, 0)
