// target.c - the table of systems that huz builds programs for, see target.h.
#include "target.h"
#include <stdio.h>
#include <string.h>

enum { MACOS_ARM64, MACOS_X64, LINUX_ARM64, LINUX_X64, WINDOWS_X64, TARGETS };

#define ARM64 ARCH_ARM64
#define X64 ARCH_X64
#define ARM64_TRIPLE "aarch64-unknown-linux-gnu"
#define X64_TRIPLE "x86_64-unknown-linux-gnu"
#define X64_CPU "-march=x86-64-v3"
#define NEW_INTEL "every Intel or AMD processor with AVX2"
// What the runtime is told about the system: clang believes that it is Linux, whatever it is.
#define FOR_LINUX "-DHUZ_NO_LIBC"
#define FOR_MACOS "-U__linux__", "-D__APPLE__", "-DHUZ_NO_HEADERS"
#define FOR_WINDOWS "-U__linux__", "-D_WIN32", "-DHUZ_NO_LIBC", "-fshort-wchar"

static const Target TARGET[TARGETS] = {
    // On Apple's processors the system needs register x18 for itself.
    [MACOS_ARM64] = {"macos-arm64", ARM64, SYS_MACOS, ARM64_TRIPLE, {"-mcpu=apple-m1", "-ffixed-x18"}, {FOR_MACOS}, "",
                     "every Apple silicon Mac"},
    [MACOS_X64] = {"macos-x64", X64, SYS_MACOS, X64_TRIPLE, {X64_CPU}, {FOR_MACOS}, "", "every Intel Mac with AVX2"},
    [LINUX_ARM64] = {"linux-arm64", ARM64, SYS_LINUX, ARM64_TRIPLE, {"-mcpu=generic"}, {FOR_LINUX}, "",
                     "every 64-bit ARM processor"},
    [LINUX_X64] = {"linux-x64", X64, SYS_LINUX, X64_TRIPLE, {X64_CPU}, {FOR_LINUX}, "", NEW_INTEL},
    [WINDOWS_X64] = {"windows-x64", X64, SYS_WINDOWS, X64_TRIPLE, {X64_CPU}, {FOR_WINDOWS}, ".exe", NEW_INTEL},
};

#if defined __APPLE__ && defined __aarch64__
enum { OWN = MACOS_ARM64 };
#elif defined __APPLE__
enum { OWN = MACOS_X64 };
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

bool target_choose(const char *name) {
  for (int i = 0; i < TARGETS; i++)
    if (!strcmp(TARGET[i].name, name)) return g_target = &TARGET[i], named = true;
  return false;
}

void target_list(void) {
  for (int i = 0; i < TARGETS; i++)
    printf("%-14s %s%s\n", TARGET[i].name, TARGET[i].runs_on, i == OWN ? " (this system)" : "");
}
