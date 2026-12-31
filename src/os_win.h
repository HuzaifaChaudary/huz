// os_win.h - part of os.c: Windows. The compiler is built with mingw-w64, which has most of the usual C functions. The
// manifest (huz.manifest) makes Windows take and give all texts as UTF-8.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>

double now_ms(void) {
  LARGE_INTEGER t, rate;
  QueryPerformanceFrequency(&rate);
  QueryPerformanceCounter(&t);
  return (double)t.QuadPart * 1e3 / (double)rate.QuadPart;
}

uint32_t os_cores(void) {
  const DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
  return n ? n : 1;
}

uint64_t os_cpu(void) { // family, model and what it can do
  uint32_t r[4], h[2];
  __asm__("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(1), "c"(0));
  h[0] = r[0];
  __asm__("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(7), "c"(0));
  h[1] = r[1] ^ r[2] * 31;
  return (uint64_t)h[1] << 32 | h[0];
}

// Windows wants to know before memory is touched. So this only reserves addresses, and a page is asked for when it is
// touched for the first time.
#define LAZY_MAX 64
static struct {
  char *at, *end;
} lazy[LAZY_MAX];
static volatile LONG nlazy;

static LONG CALLBACK first_touch(EXCEPTION_POINTERS *e) {
  if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
  char *p = (char *)e->ExceptionRecord->ExceptionInformation[1]; // NOLINT: an address
  for (LONG i = 0; i < nlazy && i < LAZY_MAX; i++) {
    if (p < lazy[i].at || p >= lazy[i].end) continue;
    const size_t step = 1 << 20;
    char *from = (char *)((uintptr_t)p & ~(uintptr_t)(step - 1));
    if (from < lazy[i].at) from = lazy[i].at;
    const size_t n = (size_t)(lazy[i].end - from);
    if (!VirtualAlloc(from, n < step ? n : step, MEM_COMMIT, PAGE_READWRITE)) no_memory();
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

void *os_pages(size_t n) {
  const LONG k = n > 1 << 20 ? InterlockedIncrement(&nlazy) - 1 : LAZY_MAX;
  if (k == 0) AddVectoredExceptionHandler(1, first_touch);
  char *p = VirtualAlloc(NULL, n, k < LAZY_MAX ? MEM_RESERVE : MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (!p) no_memory();
  if (k < LAZY_MAX) lazy[k].at = p, lazy[k].end = p + n;
  return p;
}

void *os_code_pages(size_t n) { return VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }

void os_code_ready(void *p, size_t n) {
  DWORD before;
  if (!VirtualProtect(p, n, PAGE_EXECUTE_READ, &before)) {
    fputs("huz: this system does not allow programs to be run from memory; use huz build\n", stderr);
    exit(1);
  }
  FlushInstructionCache(GetCurrentProcess(), p, n);
}

void os_code_free(void *p, size_t n) {
  (void)n;
  VirtualFree(p, 0, MEM_RELEASE);
}

bool os_own_id(uint8_t id[16]) { // when the file was written, and its size
  char path[4096];
  struct _stat64 st;
  const DWORD n = GetModuleFileNameA(NULL, path, sizeof path);
  if (!n || n >= sizeof path || _stat64(path, &st)) return false;
  memcpy(id, &st.st_mtime, 8);
  memcpy(id + 8, &st.st_size, 8);
  return true;
}

// ---------------------------------------------------------------- files
static HANDLE handle(int fd) { return (HANDLE)_get_osfhandle(fd); }

bool os_read_at(int fd, void *p, size_t n, uint64_t at) {
  OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32)};
  DWORD k;
  return ReadFile(handle(fd), p, (DWORD)n, &k, &o) && k == n;
}

bool os_write_at(int fd, const void *p, size_t n, uint64_t at) {
  OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32)};
  DWORD k;
  return WriteFile(handle(fd), p, (DWORD)n, &k, &o) && k == n;
}

bool os_replace(const char *from, const char *to) {
  // Virus scanners like to look at new files, which stops others from moving them for a moment.
  for (int i = 0; i < 20; i++) {
    if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING)) return true;
    const DWORD e = GetLastError();
    if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION) break;
    Sleep(5);
  }
  errno = EACCES;
  return false;
}

const char *os_file_name(const char *path) {
  const char *name = path;
  for (const char *s = path; *s; s++)
    if (*s == '/' || *s == '\\' || *s == ':') name = s + 1;
  return name;
}

bool os_is_program(const char *path) {
  const DWORD a = GetFileAttributesA(path);
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

void os_file_state(const char *path, uint64_t state[3]) {
  WIN32_FILE_ATTRIBUTE_DATA d;
  memset(state, 0, 3 * sizeof *state);
  if (!GetFileAttributesExA(path, GetFileExInfoStandard, &d)) return;
  state[0] = (uint64_t)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime;
  state[1] = (uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow;
}

bool os_make_executable(int fd) { return fd >= 0; } // the name says it

void os_touch(int fd) {
  FILETIME t;
  GetSystemTimeAsFileTime(&t);
  SetFileTime(handle(fd), NULL, NULL, &t);
}

void os_lock(int fd) {
  OVERLAPPED o = {.Offset = 0, .OffsetHigh = 1}; // far behind the end: a lock keeps others from reading, too
  LockFileEx(handle(fd), LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &o);
}

// The folders for settings and temporary files belong to one user, and Windows lets nobody else write there.
bool os_is_mine(int fd) { return fd >= 0; }

const char *os_temp_folder(void) {
  const char *s = getenv("LOCALAPPDATA");
  return s ? s : ".";
}

uint32_t os_user(void) { return 0; }

static bool cache_place(char *path, size_t cap) {
  const char *dir = getenv("HUZ_CACHE"), *home = getenv("LOCALAPPDATA");
  const int n = dir ? snprintf(path, cap, "%s", dir) : home && *home ? snprintf(path, cap, "%s\\huz", home) : 0;
  return n > 0 && (size_t)n < cap;
}

static bool private_folder(char *path) {
  for (char *s = path + 1;; s++) {
    const char was = *s;
    if (was && was != '/' && was != '\\') continue;
    *s = 0, CreateDirectoryA(path, NULL), *s = was;
    if (!was) break;
  }
  const DWORD a = GetFileAttributesA(path);
  return a != INVALID_FILE_ATTRIBUTES && a & FILE_ATTRIBUTE_DIRECTORY;
}

void os_each_file(const char *folder, void (*f)(void *to, const char *name, uint64_t size, int64_t used), void *to) {
  char all[4096];
  WIN32_FIND_DATAA e;
  if ((size_t)snprintf(all, sizeof all, "%s\\*", folder) >= sizeof all) return;
  HANDLE h = FindFirstFileA(all, &e);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    if (e.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
    f(to, e.cFileName, (uint64_t)e.nFileSizeHigh << 32 | e.nFileSizeLow,
      (int64_t)((uint64_t)e.ftLastWriteTime.dwHighDateTime << 32 | e.ftLastWriteTime.dwLowDateTime));
  } while (FindNextFileA(h, &e));
  FindClose(h);
}

// ---------------------------------------------------------------- processes
// Programs get one command line and cut it up themselves. This is how to write it so that they find these arguments.
static char *command_line(char *const argv[]) {
  size_t room = 1;
  for (int i = 0; argv[i]; i++) room += 2 * strlen(argv[i]) + 3;
  char *line = malloc(room), *t = line;
  if (!line) no_memory();
  for (int i = 0; argv[i]; i++) {
    const char *s = argv[i];
    const bool quote = !*s || strpbrk(s, " \t\"");
    if (i) *t++ = ' ';
    if (quote) *t++ = '"';
    for (;;) {
      size_t back = strspn(s, "\\");
      const bool twice = s[back] == '"' || (!s[back] && quote);
      memset(t, '\\', back << twice);
      t += back << twice, s += back;
      if (!*s) break;
      if (*s == '"') *t++ = '\\';
      *t++ = *s++;
    }
    if (quote) *t++ = '"';
  }
  *t = 0;
  return line;
}

typedef struct {
  HANDLE to;
  const char *p;
  size_t n;
} Feed;

static unsigned __stdcall feed(void *arg) {
  Feed *f = arg;
  DWORD k;
  for (; f->n && WriteFile(f->to, f->p, f->n < 1 << 16 ? (DWORD)f->n : 1 << 16, &k, NULL); f->p += k, f->n -= k) {
  }
  CloseHandle(f->to);
  return 0;
}

typedef struct {
  HANDLE from;
  Bytes *to;
} Collect;

static unsigned __stdcall collect(void *arg) {
  Collect *c = arg;
  DWORD k;
  for (;;) {
    make_room(c->to);
    if (!ReadFile(c->from, c->to->p + c->to->n, 1 << 16, &k, NULL) || !k) break;
    c->to->n += k;
  }
  CloseHandle(c->from);
  return 0;
}

bool os_run(char *const argv[], const void *in, size_t nin, Bytes *out, Bytes *err) {
  HANDLE theirs[3] = {0}, ours[3] = {0};
  bool ok = true;
  for (int i = 0; i < 3; i++) {
    HANDLE r = NULL, w = NULL;
    ok = ok && CreatePipe(&r, &w, NULL, 1 << 16);
    theirs[i] = i ? w : r, ours[i] = i ? r : w;
    ok = ok && SetHandleInformation(theirs[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  }
  // Other threads start processes too. This one must get its own three pipes and no others, or nobody sees the end.
  _Alignas(16) char list[256];
  size_t size = sizeof list;
  STARTUPINFOEXA start = {.StartupInfo = {.cb = sizeof start, .dwFlags = STARTF_USESTDHANDLES}};
  start.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)(void *)list;
  start.StartupInfo.hStdInput = theirs[0];
  start.StartupInfo.hStdOutput = theirs[1];
  start.StartupInfo.hStdError = theirs[2];
  PROCESS_INFORMATION pi = {0};
  ok = ok && InitializeProcThreadAttributeList(start.lpAttributeList, 1, 0, &size) &&
       UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, theirs, sizeof theirs,
                                 NULL, NULL);
  if (ok) {
    char *line = command_line(argv);
    ok = CreateProcessA(argv[0], line, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, NULL, NULL,
                        &start.StartupInfo, &pi);
    free(line);
    DeleteProcThreadAttributeList(start.lpAttributeList);
  }
  for (int i = 0; i < 3; i++) {
    if (theirs[i]) CloseHandle(theirs[i]);
    if (!ok && ours[i]) CloseHandle(ours[i]);
  }
  if (!ok) return false;
  Feed f = {ours[0], in, nin};
  Collect co = {ours[1], out}, ce = {ours[2], err};
  HANDLE t[2] = {(HANDLE)_beginthreadex(NULL, 0, feed, &f, 0, NULL), (HANDLE)_beginthreadex(NULL, 0, collect, &ce, 0, NULL)};
  if (!t[0] || !t[1]) no_memory();
  collect(&co);
  WaitForMultipleObjects(2, t, TRUE, INFINITE);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(t[0]), CloseHandle(t[1]), CloseHandle(pi.hProcess), CloseHandle(pi.hThread);
  return code == 0;
}
