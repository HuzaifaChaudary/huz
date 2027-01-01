// os.h - what the compiler wants to know from the operating system, where systems differ. The programs that huz
// makes have their own, smaller one: rt_os.h.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// What `huz build -O --portable` makes code for: every processor that huz itself runs on.
#ifdef __x86_64__
#define PORTABLE_CPU "x86-64-v3"
#define PORTABLE_ON "every Intel or AMD processor with AVX2"
#elif defined __APPLE__
#define PORTABLE_CPU "apple-m1"
#define PORTABLE_ON "every Apple silicon Mac"
#else
#define PORTABLE_CPU "generic"
#define PORTABLE_ON "every 64-bit ARM processor"
#endif

// Where results are remembered, for the help text.
#ifdef __APPLE__
#define CACHE_FOLDER "~/Library/Caches/huz"
#elif defined _WIN32
#define CACHE_FOLDER "%LOCALAPPDATA%\\huz"
#else
#define CACHE_FOLDER "~/.cache/huz"
#endif

void os_start(void); // call it first. Ends the compiler if the processor is too old
double now_ms(void);
uint32_t os_cores(void);
uint64_t os_cpu(void); // the same number on the same model of processor

// Memory full of zeros. What is never touched costs nothing, so ask for as much as could be needed.
// Ends the compiler if there is none.
void *os_pages(size_t n);

// The same for very much memory. Windows wants to know how much of it is really needed: the first n bytes, from now on.
void *os_range(size_t most);
#ifdef _WIN32
void os_range_use(void *p, size_t n);
#else
static inline void os_range_use(void *p, size_t n) { (void)p, (void)n; }
#endif

// Memory for machine code: write to it, then say that it is ready to run. NULL if the system does not allow it.
void *os_code_pages(size_t n);
void os_code_ready(void *p, size_t n);
void os_code_free(void *p, size_t n);

// ---------------------------------------------------------------- files
#ifdef _WIN32
#define O_CLOEXEC (_O_NOINHERIT | _O_BINARY)
#define O_NOFOLLOW 0
#define PROGRAM_ENDING ".exe"
#define PATH_SEPARATORS ";"
#else
#define PROGRAM_ENDING ""
#define PATH_SEPARATORS ":"
#endif

const char *os_file_name(const char *path); // without the folders
char *os_full_path(const char *path);       // from the root on, without links; or NULL. It is the caller's
bool os_is_program(const char *path);       // it exists and can be started
// Another file at this path, or a change of it, gives other numbers. Zeros if there is none.
void os_file_state(const char *path, uint64_t state[3]);

bool os_read_at(int fd, void *p, size_t n, uint64_t at); // all of it, or false
bool os_write_at(int fd, const void *p, size_t n, uint64_t at);
bool os_replace(const char *from, const char *to); // rename, also if `to` exists, in one step
bool os_make_executable(int fd);
void os_touch(int fd);   // it was used now
void os_lock(int fd);    // wait until no other process has it, until close
bool os_is_mine(int fd); // nobody but this user can have written it
void os_each_file(const char *folder, void (*f)(void *to, const char *name, uint64_t size, int64_t used), void *to);

const char *os_temp_folder(void);
uint32_t os_user(void);
bool cache_folder(char *path, size_t cap); // where results are remembered. False if there is no safe place

// ---------------------------------------------------------------- processes
typedef struct {
  uint8_t *p;
  size_t n, cap;
} Bytes;

// Run a program with this input, append what it prints. False if it could not be started or did not succeed.
bool os_run(char *const argv[], const void *in, size_t nin, Bytes *out, Bytes *err);

// ---------------------------------------------------------------- this program
// Something that no other build of this compiler has. False if it cannot be told.
bool os_own_id(uint8_t id[16]);
