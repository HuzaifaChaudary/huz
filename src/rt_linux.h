// rt_linux.h - part of rt_os.h: the interface of the Linux kernel, as far as the runtime uses it. The numbers never
// change. tests/linux/numbers.c compares them with the headers of a Linux system.
#pragma once
#ifdef __x86_64__
#define NR(x64, others) x64
#else
#define NR(x64, others) others // arm64, RISC-V and everything newer
#endif

#define __NR_read NR(0, 63)
#define __NR_write NR(1, 64)
#define __NR_close NR(3, 57)
#define __NR_fstat NR(5, 80)
#define __NR_mmap NR(9, 222)
#define __NR_munmap NR(11, 215)
#define __NR_rt_sigaction NR(13, 134)
#define __NR_madvise NR(28, 233)
#define __NR_sigaltstack NR(131, 132)
#define __NR_clock_gettime NR(228, 113)
#define __NR_exit_group NR(231, 94)
#define __NR_openat NR(257, 56)

enum { AT_FDCWD = -100 };

enum { O_RDONLY = 0, O_WRONLY = 1, O_RDWR = 2, O_CREAT = 0100, O_TRUNC = 01000, O_APPEND = 02000, O_CLOEXEC = 02000000 };

enum { PROT_READ = 1, PROT_WRITE = 2 };

enum { MAP_PRIVATE = 2, MAP_ANONYMOUS = 0x20, MAP_NORESERVE = 0x4000 };

enum { MADV_HUGEPAGE = 14 };
