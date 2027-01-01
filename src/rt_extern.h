// rt_extern.h - part of rt.c, only for programs that call functions of other libraries: finds them when the program
// starts, so that a missing one is reported at once and a call costs no search.
//
// What to find stands in a list that extern.c writes: the number of functions in 4 bytes, and for each of them three
// texts with a zero behind them: the library as the program names it; if that is a path, the folder of the source file,
// as seen from the folder of the program, or from the root on if the program runs inside the compiler; and the function.
// An empty library, and nothing behind it: the program does not call this function.
//
// Programs for Linux that need this get the C library of the system, all others for Linux have none (see exe_libc.h).
#if defined __linux__
enum { RTLD_LAZY = 1, RTLD_LOCAL = 0 };

#define RTLD_DEFAULT NULL
#define dlopen huz_libc.open
#define dlsym huz_libc.find
#define dlerror huz_libc.why
#elif !defined _WIN32
#include <dlfcn.h>
#endif

static char refused[300]; // why the system did not load a file that is there

static void refuse(const char *why) {
  const size_t n = strlen(why), most = sizeof refused - 1;
  memcpy(refused, why, n < most ? n : most);
  refused[n < most ? n : most] = 0;
}

static bool is_file(const char *path) {
  int64_t size;
  const int fd = sys_open(path, &size);
  if (fd >= 0) sys_close(fd);
  return fd >= 0;
}

static bool from_root(const char *path) { return path[0] == '/' || (path[0] && path[1] == ':'); }

#ifdef _WIN32
static void *open_file(const char *path) {
  const DWORD usual = LOAD_LIBRARY_SEARCH_DEFAULT_DIRS, beside = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | usual;
  wchar_t wide[4096], folders[8192], found[4096];
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, 4096)) return NULL;
  for (wchar_t *w = wide; *w; w++)
    if (*w == '/') *w = '\\';
  const bool whole = from_root(path);
  void *l = LoadLibraryExW(wide, NULL, whole ? beside : usual);
  if (!l && whole && is_file(path)) {
    Line why = {.n = 0};
    add_word(&why, "error ");
    add_number(&why, GetLastError());
    why.s[why.n] = 0;
    refuse(why.s);
  }
  if (l || whole) return l;
  // The system itself leaves these out here, but not the folder in which the program was started if it does not.
  // Whoever can write there could choose what it runs.
  const DWORD n = GetEnvironmentVariableW(L"PATH", folders, 8192);
  const DWORD k = n && n < 8192 ? SearchPathW(folders, wide, NULL, 4096, found, NULL) : 0;
  return k && k < 4096 && found[1] == ':' ? LoadLibraryExW(found, NULL, beside) : NULL;
}

static void *function_in(void *library, const char *name) { return (void *)(uintptr_t)GetProcAddress(library, name); }

static bool own_path(char *to, size_t cap) {
  wchar_t wide[4096];
  const DWORD n = GetModuleFileNameW(NULL, wide, 4096);
  if (!n || n == 4096 || !WideCharToMultiByte(CP_UTF8, 0, wide, -1, to, (int)cap, NULL, NULL)) return false;
  for (char *c = to; *c; c++)
    if (*c == '\\') *c = '/';
  return true;
}
#else
static void *open_file(const char *path) {
  void *l = dlopen(path, RTLD_LAZY | RTLD_LOCAL);
  const char *why = l ? NULL : dlerror();
  if (why && from_root(path) && is_file(path)) refuse(why);
  return l;
}

static void *function_in(void *library, const char *name) { return dlsym(library, name); }

#ifdef __APPLE__
int _NSGetExecutablePath(char *buf, uint32_t *size);
char *realpath(const char *path, char *to);

static bool own_path(char *to, size_t cap) {
  char path[1024]; // the longest that the system has, for the result as well
  return cap >= sizeof path && !_NSGetExecutablePath(path, &(uint32_t){sizeof path}) && realpath(path, to);
}
#else
static bool own_path(char *to, size_t cap) {
  const int64_t n =
      kernel(__NR_readlinkat, AT_FDCWD, (int64_t)(uintptr_t)"/proc/self/exe", (int64_t)to, (int64_t)cap - 1, 0, 0);
  if (n <= 0) return false;
  to[n] = 0;
  return true;
}
#endif
#endif

static void *open_parts(const char *a, const char *b, const char *c, const char *d) { // together they are the path
  const char *part[] = {a, b, c, d};
  char path[4096];
  size_t n = 0;
  for (int i = 0; i < 4; i++) {
    const size_t k = strlen(part[i]);
    if (n + k >= sizeof path) return NULL;
    memcpy(path + n, part[i], k);
    n += k;
  }
  path[n] = 0;
  return open_file(path);
}

static bool same_text(const char *a, const char *b) {
  const size_t n = strlen(a);
  return n == strlen(b) && !memcmp(a, b, n);
}

static bool has(const char *text, const char *part) {
  return huz_str_find(text, (int64_t)strlen(text), part, (int64_t)strlen(part)) >= 0;
}

static void *open_library(const char *name, const char *folder) {
  if (from_root(name)) return open_parts(name, "", "", "");
  if (from_root(folder)) return open_parts(folder, "/", name, "");
  if (has(name, "/")) { // a program that was given to somebody else has it beside itself
    char own[4096];
    if (!own_path(own, sizeof own)) return NULL;
    size_t n = strlen(own);
    while (n && own[n - 1] != '/') n--;
    own[n] = 0;
    void *l = open_parts(own, name, "", "");
    const size_t k = strlen(folder);
    if (l || n + k + 2 > sizeof own) return l;
    memcpy(own + n, folder, k);
    memcpy(own + n + k, "/", 2);
    return open_parts(own, name, "", "");
  }
#ifdef _WIN32
  if (same_text(name, "c")) return open_file("ucrtbase.dll");
  if (has(name, ".dll")) return open_file(name);
  void *l = open_parts(name, ".dll", "", "");
  return l ? l : open_parts("lib", name, ".dll", "");
#elif defined __APPLE__
  // The system would look in the folder in which the program was started, too. Whoever can write there could choose
  // what it runs, so the places stand here.
  static const char *const PLACES[] = {"/usr/lib/", "/usr/local/lib/", "/opt/homebrew/lib/", "/opt/local/lib/"};
  void *l = NULL;
  if (same_text(name, "c")) return open_file("/usr/lib/libSystem.B.dylib");
  const size_t n = strlen(name), end = sizeof ".framework" - 1;
  if (n > end && same_text(name + n - end, ".framework")) {
    char own[256];
    if (n - end >= sizeof own) return NULL;
    memcpy(own, name, n - end);
    own[n - end] = 0;
    l = open_parts("/System/Library/Frameworks/", name, "/", own);
    return l ? l : open_parts("/Library/Frameworks/", name, "/", own);
  }
  const bool whole = has(name, ".dylib");
  for (size_t i = 0; i < sizeof PLACES / sizeof *PLACES && !l; i++)
    l = open_parts(PLACES[i], whole ? "" : "lib", name, whole ? "" : ".dylib");
  return l;
#else
  if (same_text(name, "c")) return open_file("libm.so.6"); // and what it needs itself: libc.so.6
  if (has(name, ".so")) return open_file(name);
  void *l = open_parts("lib", name, ".so", "");
  // That one is often only there for whoever compiles C programs. All others find it with the number of its version.
  for (int v = 9; v >= 0 && !l; v--) l = open_parts("lib", name, ".so.", (char[]){(char)('0' + v), 0});
  for (int v = 10; v < 100 && !l; v++)
    l = open_parts("lib", name, ".so.", (char[]){(char)('0' + v / 10), (char)('0' + v % 10), 0});
  return l;
#endif
}

static void not_there(const char *a, const char *b, const char *c, const char *d) {
  Line l = {.n = 0};
  add_word(&l, a);
  add_word(&l, b);
  add_word(&l, c);
  add_word(&l, d);
  add_word(&l, "\n");
  write_all(2, l.s, l.n);
}

void huz_find_cfuns(const char *list) {
  uint32_t n;
  memcpy(&n, list, 4);
  if (!n) return;
  list += 4;
  huz_outside = 1;
  const size_t bytes = (n + 1ull) * sizeof(void *);
  void **fn = sys_pages(bytes), *library = NULL;
  const char *last = "", *in = "";
  bool missing = false;
  if (!fn || !sys_commit(fn, bytes)) huz_trap(TRAP_MEMORY, 0);
  huz_ctx.cfun = fn;
  for (uint32_t i = 0; i < n; i++) {
    const char *name = list, *folder = name + strlen(name) + 1;
    if (!*name) {
      list = folder;
      continue;
    }
    const char *what = folder + strlen(folder) + 1;
    list = what + strlen(what) + 1;
    if (!same_text(name, last) || !same_text(folder, in)) {
      refused[0] = 0;
      library = open_library(name, folder);
      last = name, in = folder;
      if (!library) {
        if (refused[0])
          not_there("huz: cannot load the library ", name, ": ", refused);
        else
          not_there("huz: there is no library ", name, has(name, "/") ? "" : " on this computer", "");
        missing = true;
      }
    }
    if (!library) continue;
    fn[i] = function_in(library, what);
    if (!fn[i]) {
      not_there("huz: the library ", name, " has no function ", what);
      missing = true;
    }
  }
  if (missing) sys_exit(1);
}

void huz_rt_flush_c(void) {
  if (!huz_ctx.cfun) return;
#ifdef _WIN32
  void *c = GetModuleHandleA("ucrtbase.dll");
  int (*flush)(void *) = c ? (int (*)(void *))(uintptr_t)function_in(c, "fflush") : NULL;
#else
  int (*flush)(void *) = (int (*)(void *))(uintptr_t)dlsym(RTLD_DEFAULT, "fflush");
#endif
  if (flush) flush(NULL);
}
