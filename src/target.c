// target.c - the table of systems that huz builds programs for, see target.h.
#include "target.h"
#include <stdio.h>
#include <string.h>

enum { MACOS_ARM64, MACOS_X64, LINUX_ARM64, LINUX_X64, LINUX_RISCV64, WINDOWS_ARM64, WINDOWS_X64, ANDROID_ARM64, TARGETS };

// What clang is told. It believes that every system is Linux, because then its objects are ELF files.
#define ARM64 ARCH_ARM64
#define X64 ARCH_X64
#define RISCV64 ARCH_RISCV64
#define ARM64_TRIPLE "aarch64-unknown-linux-gnu"
#define X64_TRIPLE "x86_64-unknown-linux-gnu"
#define RISCV64_TRIPLE "riscv64-unknown-linux-gnu"
#define X64_CPU "-march=x86-64-v3"
#define NOT_X18 "-ffixed-x18" // a register that the system needs for itself
// What the runtime is told about the system.
#define FOR_LINUX "-DHUZ_NO_LIBC"
#define FOR_MACOS "-U__linux__", "-D__APPLE__", "-DHUZ_NO_HEADERS"
#define FOR_WINDOWS "-U__linux__", "-D_WIN32", "-DHUZ_NO_LIBC", "-fshort-wchar"

static const Target TARGET[TARGETS] = {
    [MACOS_ARM64] = {"macos-arm64", ARM64, SYS_MACOS, ARM64_TRIPLE, {"-mcpu=apple-m1", NOT_X18}, {FOR_MACOS},
                     "macos-arm64", "", "every Mac with Apple silicon"},
    [MACOS_X64] = {"macos-x64", X64, SYS_MACOS, X64_TRIPLE, {X64_CPU}, {FOR_MACOS}, "macos-x64", "",
                   "Macs with an Intel processor that has AVX2"},
    [LINUX_ARM64] = {"linux-arm64", ARM64, SYS_LINUX, ARM64_TRIPLE, {"-mcpu=generic"}, {FOR_LINUX}, "linux-arm64", "",
                     "every 64-bit ARM processor"},
    [LINUX_X64] = {"linux-x64", X64, SYS_LINUX, X64_TRIPLE, {X64_CPU}, {FOR_LINUX}, "linux-x64", "",
                   "Intel and AMD processors with AVX2"},
    [LINUX_RISCV64] = {"linux-riscv64", RISCV64, SYS_LINUX, RISCV64_TRIPLE,
                       {"-march=rv64gc", "-mabi=lp64d", "-mno-relax"}, {FOR_LINUX}, NULL, "",
                       "every 64-bit RISC-V processor that runs Linux (rv64gc). Always built with clang"},
    [WINDOWS_ARM64] = {"windows-arm64", ARM64, SYS_WINDOWS, ARM64_TRIPLE, {"-mcpu=generic", NOT_X18}, {FOR_WINDOWS},
                       "windows-arm64", ".exe", "Windows 11 on ARM processors"},
    [WINDOWS_X64] = {"windows-x64", X64, SYS_WINDOWS, X64_TRIPLE, {X64_CPU}, {FOR_WINDOWS}, "windows-x64", ".exe",
                     "Intel and AMD processors with AVX2"},
    // A program without any library runs there as on Linux. Not an app, but what an app or a terminal starts.
    [ANDROID_ARM64] = {"android-arm64", ARM64, SYS_LINUX, ARM64_TRIPLE, {"-mcpu=generic", NOT_X18}, {FOR_LINUX},
                       "linux-arm64", "", "command line programs for Android. Not tested on a phone"},
};

#if defined __APPLE__ && defined __aarch64__
enum { OWN = MACOS_ARM64 };
#elif defined __APPLE__
enum { OWN = MACOS_X64 };
#elif defined _WIN32 && defined __aarch64__
enum { OWN = WINDOWS_ARM64 };
#elif defined _WIN32
enum { OWN = WINDOWS_X64 };
#elif defined __aarch64__
enum { OWN = LINUX_ARM64 };
#else
enum { OWN = LINUX_X64 };
#endif

const Target *g_target = &TARGET[OWN];
static bool named;

bool target_is_named(void) { return named; }

bool target_runs_here(void) { return g_target == &TARGET[OWN]; }

bool target_has_own_processor(void) { return g_target->arch == TARGET[OWN].arch; }

bool target_is_instant(void) { return for_arm64() || for_x64(); }

bool target_choose(const char *name) {
  for (int i = 0; i < TARGETS; i++)
    if (!strcmp(TARGET[i].name, name)) return g_target = &TARGET[i], named = true;
  return false;
}

void target_list(void) {
  for (int i = 0; i < TARGETS; i++)
    printf("%-14s %s%s\n", TARGET[i].name, TARGET[i].runs_on, i == OWN ? " (this system)" : "");
}
