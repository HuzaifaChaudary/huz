// target.h - the systems that huz builds programs for (huz build --target NAME).
//
// Everything that depends on the processor or the system of a program asks g_target. `#if __aarch64__` and the like
// answer another question: on which machine does the compiler itself run?
//
// A new system starts with a row in target.c. What else it needs says docs/internals.md, "Programs for other systems".
#pragma once
#include <stdbool.h>

typedef enum { ARCH_ARM64, ARCH_X64, ARCH_RISCV64 } Arch;

typedef enum { SYS_MACOS, SYS_LINUX, SYS_WINDOWS } System;

typedef struct {
  const char *name; // for --target
  Arch arch;
  System system;
  const char *triple;     // as clang names it. Only the instructions and the calls count: see linker.h
  const char *cpu[5];     // (NULL behind them) clang's flags for the oldest processor that runs the programs
  const char *runtime[6]; // and those that the runtime needs besides, as in runtime.mk
  const char *finished;   // the name of the finished runtime inside this compiler (runtime.mk), if there is one
  const char *ending;     // of an executable
  const char *runs_on;
} Target;

extern const Target *g_target; // of the program that is built. At first the system that huz itself runs on

bool target_is_named(void);           // with --target? Then linker.c makes the program, the same one on every system
bool target_runs_here(void);          // can this computer start its programs?
bool target_has_own_processor(void);  // perhaps with another system
bool target_is_instant(void);         // does one of the two code generators know its processor, or has clang to do it?
bool target_choose(const char *name); // false: there is none with this name
void target_list(void);               // `huz targets`

static inline bool for_arm64(void) { return g_target->arch == ARCH_ARM64; }

static inline bool for_x64(void) { return g_target->arch == ARCH_X64; }

// Apple's own processors, which are quick and slow at other things than those of ARM's servers.
static inline bool for_apple(void) { return g_target->arch == ARCH_ARM64 && g_target->system == SYS_MACOS; }
