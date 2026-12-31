// os.h - what the compiler wants to know from the operating system, where systems differ. The programs that huz
// makes have their own, smaller one: rt_os.h.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Where results are remembered, for the help text.
#ifdef __APPLE__
#define CACHE_FOLDER "~/Library/Caches/huz"
#else
#define CACHE_FOLDER "~/.cache/huz"
#endif

double now_ms(void);
uint32_t os_cores(void);
uint64_t os_cpu(void); // the same number on the same model of processor

// Memory full of zeros. What is never touched costs nothing, so ask for as much as could be needed.
// Ends the compiler if there is none.
void *os_pages(size_t n);

// Memory for machine code: write to it, then say that it is ready to run. NULL if the system does not allow it.
void *os_code_pages(size_t n);
void os_code_ready(void *p, size_t n);

// Something that no other build of this compiler has. False if it cannot be told.
bool os_own_id(uint8_t id[16]);
