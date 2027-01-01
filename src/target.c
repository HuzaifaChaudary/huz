// target.c - the table of systems that huz builds programs for, see target.h.
#include "target.h"
#include <stdio.h>
#include <string.h>

enum { MACOS_ARM64, MACOS_X64, LINUX_ARM64, LINUX_X64, WINDOWS_X64, TARGETS };

static const Target TARGET[TARGETS] = {
    [MACOS_ARM64] = {"macos-arm64", ARCH_ARM64, SYS_MACOS, "aarch64-unknown-linux-gnu", {"-mcpu=apple-m1"}, "",
                     "every Apple silicon Mac"},
    [MACOS_X64] = {"macos-x64", ARCH_X64, SYS_MACOS, "x86_64-unknown-linux-gnu", {"-march=x86-64-v3"}, "",
                   "every Intel Mac with AVX2"},
    [LINUX_ARM64] = {"linux-arm64", ARCH_ARM64, SYS_LINUX, "aarch64-unknown-linux-gnu", {"-mcpu=generic"}, "",
                     "every 64-bit ARM processor"},
    [LINUX_X64] = {"linux-x64", ARCH_X64, SYS_LINUX, "x86_64-unknown-linux-gnu", {"-march=x86-64-v3"}, "",
                   "every Intel or AMD processor with AVX2"},
    [WINDOWS_X64] = {"windows-x64", ARCH_X64, SYS_WINDOWS, "x86_64-unknown-linux-gnu", {"-march=x86-64-v3"}, ".exe",
                     "every Intel or AMD processor with AVX2"},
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

bool target_is_own(void) { return g_target == &TARGET[OWN]; }

bool target_choose(const char *name) {
  for (int i = 0; i < TARGETS; i++)
    if (!strcmp(TARGET[i].name, name)) return g_target = &TARGET[i], true;
  return false;
}

void target_list(void) {
  for (int i = 0; i < TARGETS; i++)
    printf("%-14s %s%s\n", TARGET[i].name, TARGET[i].runs_on, i == OWN ? " (this system)" : "");
}
