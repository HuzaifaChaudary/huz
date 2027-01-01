// rt_win.h - part of rt_os.h: the same functions for Windows. Paths and arguments are UTF-8 in huz, UTF-16 there.
#ifdef HUZ_NO_HEADERS
#include "rt_kernel32.h"
#else
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#undef TEXT
#undef INFINITE // rt_num.h uses these names
#endif

static HANDLE sys_handle(int64_t fd) { // 0, 1 and 2 are the standard streams, everything else is a handle
  return fd == 0   ? GetStdHandle(STD_INPUT_HANDLE)
         : fd == 1 ? GetStdHandle(STD_OUTPUT_HANDLE)
         : fd == 2 ? GetStdHandle(STD_ERROR_HANDLE)
                   : (HANDLE)(intptr_t)fd;
}

static int64_t sys_write(int fd, const char *p, int64_t n) {
  DWORD k = 0;
  return WriteFile(sys_handle(fd), p, n < 1 << 30 ? (DWORD)n : 1u << 30, &k, NULL) ? (int64_t)k : -1;
}

static int64_t sys_read(int fd, char *p, int64_t n) {
  DWORD k = 0;
  if (ReadFile(sys_handle(fd), p, n < 1 << 30 ? (DWORD)n : 1u << 30, &k, NULL)) return k;
  return GetLastError() == ERROR_BROKEN_PIPE ? 0 : -1; // the other side has closed it: the end
}

static int sys_close(int fd) { return CloseHandle(sys_handle(fd)) != 0; }

static HANDLE sys_file(const char *path, DWORD access, DWORD share, DWORD how) {
  wchar_t wide[4096];
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, 4096)) return INVALID_HANDLE_VALUE;
  return CreateFileW(wide, access, share, NULL, how, FILE_ATTRIBUTE_NORMAL, NULL);
}

static int sys_open(const char *path, int64_t *size) { // a folder cannot be opened this way
  HANDLE h = sys_file(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING);
  LARGE_INTEGER n = {.QuadPart = 0};
  if (h == INVALID_HANDLE_VALUE) return -1;
  *size = GetFileSizeEx(h, &n) ? n.QuadPart : 0;
  return (int)(intptr_t)h; // handles fit into 32 bits, says Microsoft
}

static int sys_create(const char *path) {
  HANDLE h = sys_file(path, GENERIC_WRITE, FILE_SHARE_READ, CREATE_ALWAYS);
  return h == INVALID_HANDLE_VALUE ? -1 : (int)(intptr_t)h;
}

// Addresses cost nothing here either, but memory has to be asked for before it is touched: see sys_commit.
__attribute__((unused)) static void *sys_pages(size_t n) { return VirtualAlloc(NULL, n, MEM_RESERVE, PAGE_READWRITE); }

__attribute__((unused)) static bool sys_commit(void *p, size_t n) {
  return VirtualAlloc(p, n, MEM_COMMIT, PAGE_READWRITE) != NULL;
}

__attribute__((unused)) static void sys_unpages(void *p, size_t n) {
  (void)n;
  VirtualFree(p, 0, MEM_RELEASE);
}

static int64_t sys_clock(void) {
  static LARGE_INTEGER rate; // ticks per second
  LARGE_INTEGER t;
  if (!rate.QuadPart) QueryPerformanceFrequency(&rate);
  QueryPerformanceCounter(&t);
  const int64_t s = t.QuadPart / rate.QuadPart, rest = t.QuadPart % rate.QuadPart;
  return s * 1000000000 + rest * 1000000000 / rate.QuadPart;
}

static _Noreturn void sys_exit(int code) {
  ExitProcess((UINT)code);
  __builtin_unreachable();
}

static void (*sys_handler)(void);

static LONG CALLBACK sys_fault(EXCEPTION_POINTERS *e) {
  const DWORD what = e->ExceptionRecord->ExceptionCode;
  if (what == EXCEPTION_STACK_OVERFLOW || what == EXCEPTION_ACCESS_VIOLATION || what == EXCEPTION_IN_PAGE_ERROR)
    sys_handler();
  return EXCEPTION_CONTINUE_SEARCH;
}

static void sys_on_fault(void (*handler)(void)) {
  ULONG left = 65536; // what the handler can use after the stack has overflowed
  sys_handler = handler;
  SetThreadStackGuarantee(&left);
  AddVectoredExceptionHandler(1, sys_fault);
}

#ifdef HUZ_NO_LIBC
#if defined __x86_64__ && !defined HUZ_LINKED
// Compilers call this before a function takes more than a page of stack, which has to be touched page by page.
__asm__(".text\n.globl ___chkstk_ms\n___chkstk_ms:\n  push %rcx\n  push %rax\n  lea 24(%rsp), %rcx\n"
        "  cmp $4096, %rax\n  jb 2f\n"
        "1:\n  sub $4096, %rcx\n  orb $0, (%rcx)\n  sub $4096, %rax\n  cmp $4096, %rax\n  ja 1b\n"
        "2:\n  sub %rax, %rcx\n  orb $0, (%rcx)\n  pop %rax\n  pop %rcx\n  ret\n");
#endif

// Cut the command line into arguments as every C program on Windows does. Gives how many there are; without `to` it only
// counts, and *chars is how much room the texts need.
static int sys_arguments(const wchar_t *s, char **argv, char *to, int64_t *chars) {
  int n = 0;
  int64_t used = 0;
  bool first = true; // in the name of the program a backslash is only a backslash
  for (;;) {
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) break;
    if (argv) argv[n] = to + used;
    n++;
    bool quoted = false;
    while (*s && (quoted || (*s != ' ' && *s != '\t'))) {
      int slashes = 0;
      while (*s == '\\' && !first) s++, slashes++;
      const bool quote = *s == '"';
      for (int k = quote ? slashes / 2 : slashes; k > 0; k--, used++)
        if (to) to[used] = '\\';
      if (quote && !(slashes & 1)) {
        if (quoted && !first && s[1] == '"') { // two of them inside quotes stand for one
          if (to) to[used] = '"';
          used++, s++;
        } else {
          quoted = !quoted;
        }
        s++;
        continue;
      }
      if (!*s || (slashes && !quote)) continue;
      const int units = s[0] >= 0xd800 && s[0] < 0xdc00 && s[1] >= 0xdc00 && s[1] < 0xe000 ? 2 : 1;
      char c[8];
      const int k = WideCharToMultiByte(CP_UTF8, 0, s, units, c, sizeof c, NULL, NULL);
      for (int i = 0; i < k; i++, used++)
        if (to) to[used] = c[i];
      s += units;
    }
    if (to) to[used] = 0;
    used++;
    first = false;
  }
  *chars = used;
  return n;
}

int sys_main(int argc, char **argv); // main of stub.c or rt.c

__attribute__((used)) void sys_start(void) { // Windows starts a program here
  const wchar_t *line = GetCommandLineW();
  int64_t chars;
  const int n = sys_arguments(line, NULL, NULL, &chars);
  char **argv =
      VirtualAlloc(NULL, ((size_t)n + 1) * sizeof *argv + (size_t)chars, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (!argv) ExitProcess(101);
  sys_arguments(line, argv, (char *)(argv + n + 1), &chars);
  if (GetConsoleOutputCP() != CP_UTF8) SetConsoleOutputCP(CP_UTF8);
  ExitProcess((UINT)sys_main(n, argv));
}
#endif
