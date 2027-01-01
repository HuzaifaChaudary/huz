// rt_proc_win.h - part of rt_proc.h: the same functions for Windows.

// ---------------------------------------------------------------- time
static int64_t ns_of(FILETIME t) { // since 1970; Windows counts steps of 100 ns since 1601
  const int64_t steps = (int64_t)((uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime) - 116444736000000000;
  return steps < -92233720368547758 ? INT64_MIN : steps > 92233720368547758 ? INT64_MAX : steps * 100;
}

HUZ_ABI int64_t huz_os_now(void) {
  huz_outside = 1;
  FILETIME t;
  GetSystemTimePreciseAsFileTime(&t);
  return ns_of(t);
}

HUZ_ABI void huz_os_sleep(int64_t ms) {
  huz_outside = 1;
  huz_rt_flush();
  rest_until(until(ms < 0 ? 0 : ms));
}

static bool nap(int64_t *ns, int64_t deadline) { // false: the time is up, or Ctrl-C came
  const int64_t now = sys_clock();
  if (now >= deadline || !rest_until(now + *ns < deadline ? now + *ns : deadline)) return false;
  if (*ns < 5000000) *ns *= 2;
  return true;
}

// ---------------------------------------------------------------- the environment
HUZ_ABI HuzPN huz_os_env(const char *p, int64_t n) { // null if it is not set
  huz_outside = 1;
  if (!n || memchr(p, 0, (size_t)n) || memchr(p, '=', (size_t)n)) return (HuzPN){NULL, 0};
  int64_t size;
  wchar_t *name = wide_of(p, n, &size);
  HuzPN r = {NULL, 0};
  SetLastError(0);
  for (DWORD units = GetEnvironmentVariableW(name, NULL, 0); units || !GetLastError();) {
    const int64_t room = ((int64_t)units + 1) * (int64_t)sizeof(wchar_t);
    wchar_t *value = huz_alloc(room);
    value[0] = 0;
    const DWORD now = GetEnvironmentVariableW(name, value, units + 1);
    if (now <= units) {
      Grow g = {0};
      grow_wide(&g, value, now);
      r = grow_end(&g);
    }
    huz_free(value, room);
    if (now <= units) break;
    units = now; // another thread has made it longer
  }
  huz_free(name, size);
  return r;
}

HUZ_ABI HuzPN huz_os_env_at(int64_t i) { // NAME=value, null behind the last one
  huz_outside = 1;
  wchar_t *all = GetEnvironmentStringsW();
  HuzPN r = {NULL, 0};
  for (const wchar_t *s = all; s && *s; s += wide_len(s) + 1) {
    if (*s == '=' || i-- > 0) continue; // =C: is the folder of a drive, and no variable
    Grow g = {0};
    grow_wide(&g, s, wide_len(s));
    r = grow_end(&g);
    break;
  }
  if (all) FreeEnvironmentStringsW(all);
  return r;
}

HUZ_ABI int64_t huz_os_env_set(const char *p, int64_t n, const char *value, int64_t m, int64_t remove) {
  static const char WHAT[] = "cannot set";
  huz_outside = 1;
  if (!n || memchr(p, 0, (size_t)n) || memchr(p, '=', (size_t)n))
    return refused(WHAT, p, n, "this is no name for a variable");
  if (m && memchr(value, 0, (size_t)m)) return refused(WHAT, p, n, "the value has a zero byte");
  int64_t size, more;
  wchar_t *name = wide_of(p, n, &size), *to = wide_of(value, m, &more);
  const int64_t r =
      SetEnvironmentVariableW(name, remove ? NULL : to) || (remove && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
          ? 1
          : failed(WHAT, p, n, win_error());
  huz_free(name, size), huz_free(to, more);
  return r;
}

// ---------------------------------------------------------------- this program
HUZ_ABI HuzPN huz_os_folder(void) {
  huz_outside = 1;
  wchar_t s[PATH_UNITS];
  const DWORD n = GetCurrentDirectoryW(PATH_UNITS, s);
  if (!n || n >= PATH_UNITS) return (void)failed("cannot tell the folder", "", 0, win_error()), (HuzPN){NULL, 0};
  return plain_path(s, n);
}

HUZ_ABI int64_t huz_os_enter(const char *p, int64_t n) {
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, "cannot go to")) return -1;
  return SetCurrentDirectoryW(path.s) ? 1 : failed("cannot go to", p, n, win_error());
}

HUZ_ABI HuzPN huz_os_program(void) { // the path of the file that runs
  huz_outside = 1;
  wchar_t s[PATH_UNITS];
  const DWORD n = GetModuleFileNameW(NULL, s, PATH_UNITS);
  if (!n || n >= PATH_UNITS) return (void)failed("cannot tell the program", "", 0, win_error()), (HuzPN){NULL, 0};
  return plain_path(s, n);
}

HUZ_ABI HuzPN huz_os_computer(void) { // its name in the network
  huz_outside = 1;
  wchar_t s[256];
  DWORD n = 256;
  if (!GetComputerNameExW(ComputerNameDnsHostname, s, &n)) n = 0;
  Grow g = {0};
  grow_wide(&g, s, n);
  return grow_end(&g);
}

HUZ_ABI int64_t huz_os_random(uint8_t *p, int64_t n) { // fills the list with bytes that nobody can foretell
  typedef LONG(WINAPI * Fill)(void *, uint8_t *, ULONG, ULONG);
  static Fill fill;
  huz_outside = 1;
  if (!fill) {
    HMODULE lib = LoadLibraryExW(L"bcrypt.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (lib) fill = (Fill)(void (*)(void))GetProcAddress(lib, "BCryptGenRandom");
    if (!fill) return failed("cannot make random bytes", "", 0, win_error());
  }
  for (int64_t i = 0; i < n;) {
    const ULONG some = n - i < 1 << 20 ? (ULONG)(n - i) : 1 << 20;
    if (fill(NULL, p + i, some, 2 /* the one that the system prefers */) < 0)
      return failed("cannot make random bytes", "", 0, -EIO);
    i += some;
  }
  return 1;
}

HUZ_ABI void huz_os_flush(void) { huz_rt_flush(); }

static bool is_console(HANDLE h) {
  DWORD mode;
  return h && h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode);
}

HUZ_ABI int64_t huz_os_number(int64_t which) {
  huz_outside = 1;
  switch (which) {
  case N_CORES: { // those that the program may use
    DWORD_PTR own = 0, all = 0;
    const int64_t n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (n > 64 || !GetProcessAffinityMask(GetCurrentProcess(), &own, &all) || !own) return n > 0 ? n : 1;
    return __builtin_popcountll(own);
  }
  case N_PID: return GetCurrentProcessId();
  case N_SYSTEM: return 3;
#ifdef __aarch64__
  case N_PROCESSOR: return 1;
#else
  case N_PROCESSOR: return 2;
#endif
  case N_MEMORY: {
    MEMORYSTATUSEX m = {.dwLength = sizeof m};
    return GlobalMemoryStatusEx(&m) ? (int64_t)m.ullTotalPhys : 0;
  }
  case N_COLUMNS:
  case N_ROWS:
    for (int h = 1; h <= 2; h++) { // the output, the error output
      CONSOLE_SCREEN_BUFFER_INFO w;
      if (!GetConsoleScreenBufferInfo(sys_handle(h), &w)) continue;
      return which == N_COLUMNS ? w.srWindow.Right - w.srWindow.Left + 1 : w.srWindow.Bottom - w.srWindow.Top + 1;
    }
    return 0;
  default: return which >= N_TERMINAL && which < N_TERMINAL + 3 && is_console(sys_handle(which - N_TERMINAL));
  }
}

// ---------------------------------------------------------------- finding a program
static bool is_file(const wchar_t *path) {
  const DWORD a = GetFileAttributesW(path);
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool same_end(const wchar_t *s, int64_t n, const char *end) { // letters in any case
  const int64_t m = (int64_t)strlen(end);
  for (int64_t i = 0; i < m; i++)
    if (n < m || (s[n - m + i] | 32) != (end[i] | 32)) return false;
  return true;
}

// The n units in `to` are a path. Is there a program of this name, or with one of the usual endings?
static bool is_program(wchar_t *to, int64_t n) {
  static const char ENDS[][5] = {".exe", ".com", ".bat", ".cmd"};
  for (int i = 0; i < 4; i++)
    if (same_end(to, n, ENDS[i]) && is_file(to)) return true;
  if (n + 5 > PATH_UNITS) return false;
  for (int i = 0; i < 4; i++) {
    for (int k = 0; k < 5; k++) to[n + k] = (wchar_t)ENDS[i][k];
    if (is_file(to)) return true;
  }
  to[n] = 0;
  return is_file(to);
}

// Where the program is that a command names: in `folder` if the name has a \, else in the folders of PATH and in those of
// Windows. Not in the folder of this program as Windows does it: what lies around there is not what somebody wants to run.
static bool find_program(const wchar_t *name, const wchar_t *folder, wchar_t *to) {
  const int64_t n = wide_len(name);
  bool whole = false, part = false;
  for (int64_t i = 0; i < n; i++) whole |= name[i] == ':', part |= name[i] == '\\';
  whole |= name[0] == '\\';
  if (n >= PATH_UNITS) return false;
  if (whole || (part && !*folder)) {
    memcpy(to, name, (size_t)(n + 1) * sizeof *to);
    return is_program(to, n);
  }
  int64_t size = 0;
  wchar_t *path = NULL, system[PATH_UNITS];
  const wchar_t *at = folder;
  if (!part) {
    size = ((int64_t)GetEnvironmentVariableW(L"PATH", NULL, 0) + 1) * (int64_t)sizeof *path;
    path = huz_alloc(size);
    path[0] = 0;
    if (GetEnvironmentVariableW(L"PATH", path, (DWORD)(size / 2)) >= size / 2) path[0] = 0;
    at = path;
  }
  bool found = false;
  for (int round = 0; round < 3 && !found; round++) {
    while (*at && !found) {
      int64_t k = 0;
      while (*at && (part || *at != ';')) {
        if (*at != '"' && k < PATH_UNITS) to[k++] = *at;
        at++;
      }
      if (*at) at++;
      if (!k || k + 1 + n >= PATH_UNITS) continue;
      if (to[k - 1] != '\\') to[k++] = '\\';
      memcpy(to + k, name, (size_t)(n + 1) * sizeof *to);
      found = is_program(to, k + n);
    }
    if (part) break;
    const UINT k = round ? GetWindowsDirectoryW(system, PATH_UNITS) : GetSystemDirectoryW(system, PATH_UNITS);
    if (!k || k >= PATH_UNITS) break;
    at = system;
  }
  if (path) huz_free(path, size);
  return found;
}

// ---------------------------------------------------------------- starting a program
typedef struct { // those that have been started, until their end has been asked for
  int64_t pid;
  HANDLE process;
} Started;

static Grow all_started;

static Started *started(int64_t pid) { // or NULL
  Started *s = (Started *)(void *)all_started.p;
  for (int64_t i = 0; i < all_started.n / (int64_t)sizeof *s; i++)
    if (s[i].pid == pid) return &s[i];
  return NULL;
}

static void units_add(Grow *g, const wchar_t *s, int64_t n) { grow_add(g, (const char *)s, n * (int64_t)sizeof *s); }

static void unit_add(Grow *g, wchar_t c) { units_add(g, &c, 1); }

// A program gets one text and cuts it into arguments itself. Nearly all follow the same rules, which this undoes: a quote
// inside is \", and backslashes count twice in front of one.
static void argument_add(Grow *g, const wchar_t *s, bool always) {
  bool quote = always || !*s;
  for (const wchar_t *p = s; *p; p++) quote |= *p == ' ' || *p == '\t' || *p == '\n' || *p == '\v' || *p == '"';
  if (!quote) {
    units_add(g, s, wide_len(s));
    return;
  }
  int64_t slashes = 0;
  unit_add(g, '"');
  for (; *s; s++) {
    if (*s == '"')
      for (int64_t i = 0; i < slashes + 1; i++) unit_add(g, '\\');
    slashes = *s == '\\' ? slashes + 1 : 0;
    unit_add(g, *s);
  }
  for (int64_t i = 0; i < slashes; i++) unit_add(g, '\\');
  unit_add(g, '"');
}

// h[i]: this program's end of the pipe for stream i, if `how` wants one. aside: see make_pipe
static int64_t start(const Str *words, int64_t count, int64_t how, HANDLE *h, bool aside) {
  static const char WHAT[] = "cannot start";
  for (int i = 0; i < 3; i++) h[i] = NULL;
  if (count < 2 || !words[1].n) return refused(WHAT, "", 0, "the command is empty");
  const char *name = words[1].p;
  const int64_t nname = words[1].n;
  for (int64_t i = 0; i < count; i++)
    if (words[i].n && memchr(words[i].p, 0, (size_t)words[i].n))
      return refused(WHAT, name, nname, "an argument has a zero byte");
  Path folder = {0};
  if (words[0].n) {
    if (!path_of(&folder, words[0].p, words[0].n, "cannot run a program in")) return -1;
    const DWORD a = GetFileAttributesW(folder.s);
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY))
      return failed("cannot run a program in", words[0].p, words[0].n,
                    a == INVALID_FILE_ATTRIBUTES ? -ENOENT : -ENOTDIR);
  }
  int64_t size;
  wchar_t *text = wide_of(name, nname, &size);
  for (wchar_t *p = text; *p; p++)
    if (*p == '/') *p = '\\';
  wchar_t program[PATH_UNITS + 8];
  const bool found = find_program(text, folder.s, program);
  huz_free(text, size);
  if (!found) return failed(WHAT, name, nname, -ENOENT);

  // A batch file is read by cmd.exe, which has rules of its own. What could become a command of its own there is refused.
  const int64_t nprogram = wide_len(program);
  const bool batch = same_end(program, nprogram, ".bat") || same_end(program, nprogram, ".cmd");
  Grow line = {0};
  if (batch) units_add(&line, L"cmd.exe /d /e:ON /v:OFF /c \"", 28);
  argument_add(&line, program, true);
  bool safe = true;
  for (int64_t i = 2; i < count; i++) {
    text = wide_of(words[i].p, words[i].n, &size);
    for (const wchar_t *p = text; batch && *p; p++) safe &= *p != '"' && *p != '%' && *p != '\r' && *p != '\n';
    unit_add(&line, ' ');
    argument_add(&line, text, batch);
    huz_free(text, size);
  }
  if (batch) {
    unit_add(&line, '"');
    const UINT n = GetSystemDirectoryW(program, PATH_UNITS - 10);
    memcpy(program + n, L"\\cmd.exe", 9 * sizeof *program);
  }
  unit_add(&line, 0);
  if (!safe || line.n / 2 > 32767) {
    grow_drop(&line);
    return safe ? failed(WHAT, name, nname, -E2BIG)
                : refused(WHAT, name, nname, "a batch file cannot take an argument with a quote, a % or a line end");
  }

  // Its streams. Only these three handles are given to it, and no other that happens to be open.
  STARTUPINFOEXW s = {.StartupInfo = {.cb = sizeof s, .dwFlags = STARTF_USESTDHANDLES}};
  HANDLE theirs[3] = {NULL, NULL, NULL}, give[3];
  SECURITY_ATTRIBUTES can = {sizeof can, NULL, TRUE};
  int64_t r = 0;
  int n = 0;
  for (int i = 0; i < 3 && r >= 0; i++) {
    const int64_t where = how >> 2 * i & 3;
    if (where == S_PIPE) {
      HANDLE both[2] = {NULL, NULL};
      r = make_pipe(both, i == 0, aside);
      if (r >= 0) h[i] = both[i == 0], theirs[i] = both[i != 0];
    } else if (where == S_NOTHING) {
      theirs[i] = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &can,
                              OPEN_EXISTING, 0, NULL);
      if (theirs[i] == INVALID_HANDLE_VALUE) theirs[i] = NULL, r = win_error();
    } else {
      const HANDLE here = where == S_OUT && theirs[1] ? theirs[1] : sys_handle(where == S_OUT ? 1 : i),
                   me = GetCurrentProcess();
      if (!here || here == INVALID_HANDLE_VALUE ||
          !DuplicateHandle(me, here, me, &theirs[i], 0, TRUE, DUPLICATE_SAME_ACCESS))
        theirs[i] = NULL; // a program without a window and without streams
    }
    if (theirs[i]) give[n++] = theirs[i];
  }
  s.StartupInfo.hStdInput = theirs[0], s.StartupInfo.hStdOutput = theirs[1], s.StartupInfo.hStdError = theirs[2];
  _Alignas(16) char room[256];
  SIZE_T most = sizeof room;
  PROCESS_INFORMATION p = {0};
  s.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)(void *)room;
  huz_rt_flush();
  if (r >= 0 && !InitializeProcThreadAttributeList(s.lpAttributeList, 1, 0, &most)) r = win_error();
  if (r >= 0) {
    const DWORD flags = EXTENDED_STARTUPINFO_PRESENT | (GetConsoleCP() ? 0 : CREATE_NO_WINDOW);
    if ((n && !UpdateProcThreadAttribute(s.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, give,
                                         (SIZE_T)n * sizeof *give, NULL, NULL)) ||
        !CreateProcessW(program, (wchar_t *)(void *)line.p, NULL, NULL, n > 0, flags, NULL, *folder.s ? folder.s : NULL,
                        &s.StartupInfo, &p))
      r = win_error();
    DeleteProcThreadAttributeList(s.lpAttributeList);
  }
  grow_drop(&line);
  for (int i = 0; i < 3; i++) shut(theirs[i]);
  if (r < 0) {
    for (int i = 0; i < 3; i++) shut(h[i]), h[i] = NULL;
    return failed(WHAT, name, nname, r);
  }
  CloseHandle(p.hThread);
  const Started new = {.pid = p.dwProcessId, .process = p.hProcess};
  grow_add(&all_started, (const char *)&new, sizeof new);
  return new.pid;
}

HUZ_ABI int64_t huz_proc_start(const Str *words, int64_t count, int64_t how) {
  huz_outside = 1;
  HANDLE h[3];
  const int64_t pid = start(words, count, how, h, false);
  for (int i = 0; i < 3; i++) started_pipe[i] = h[i] ? (int64_t)(intptr_t)h[i] : -1;
  return pid;
}

// ---------------------------------------------------------------- its end
static int64_t ended_with(Started *s) { // its exit code; forgets it
  DWORD code = 0;
  GetExitCodeProcess(s->process, &code);
  CloseHandle(s->process);
  all_started.n -= (int64_t)sizeof *s;
  *s = *(Started *)(void *)(all_started.p + all_started.n);
  return code;
}

HUZ_ABI int64_t huz_proc_wait(int64_t pid, int64_t ms) { // its exit code, or -2 if it still runs
  huz_outside = 1;
  huz_rt_flush();
  Started *s = started(pid);
  if (!s) return failed("cannot wait for a program", "", 0, -ECHILD);
  const int64_t r = ms ? wait_object(s->process, until(ms)) : 0;
  return r > 0 || WaitForSingleObject(s->process, 0) == WAIT_OBJECT_0 ? ended_with(s) : -2;
}

HUZ_ABI int64_t huz_proc_kill(int64_t pid, int64_t now) { // the codes are those of Unix for the same
  huz_outside = 1;
  Started *s = started(pid);
  if (!s) return failed("cannot end a program", "", 0, -ESRCH);
  if (TerminateProcess(s->process, now ? 137 : 143) || WaitForSingleObject(s->process, 0) == WAIT_OBJECT_0) return 1;
  return failed("cannot end a program", "", 0, win_error());
}

HUZ_ABI int64_t huz_proc_pipe(int64_t which) { // this program's end of a pipe of the last proc_start, or -1
  const int64_t h = started_pipe[which];
  started_pipe[which] = -1;
  return h;
}

// ---------------------------------------------------------------- running a program to its end
typedef struct {
  HANDLE pipe; // NULL: nothing more to do
  OVERLAPPED o;
  bool busy; // Windows is reading or writing
} Stream;

static void stream_end(Stream *s) {
  DWORD k;
  if (s->busy) {
    CancelIoEx(s->pipe, &s->o);
    GetOverlappedResult(s->pipe, &s->o, &k, TRUE);
  }
  shut(s->pipe);
  shut(s->o.hEvent);
  *s = (Stream){0};
}

// Goes on with reading into `to`, or with writing what is left at *in, until that has to wait.
static void stream_go(Stream *s, Grow *to, const char **in, int64_t *nin) {
  while (s->pipe) {
    DWORD k = 0;
    if (!s->busy) {
      const HANDLE event = s->o.hEvent;
      s->o = (OVERLAPPED){.hEvent = event};
      const BOOL now = to ? ReadFile(s->pipe, grow_room(to, 65536), 65536, NULL, &s->o)
                          : WriteFile(s->pipe, *in, *nin < 65536 ? (DWORD)*nin : 65536, NULL, &s->o);
      if (!now && GetLastError() != ERROR_IO_PENDING) return stream_end(s);
      s->busy = true;
    }
    if (!GetOverlappedResult(s->pipe, &s->o, &k, FALSE)) {
      if (GetLastError() == ERROR_IO_INCOMPLETE) return;
      s->busy = false;
      return stream_end(s);
    }
    s->busy = false;
    if (to)
      to->n += k;
    else
      *in += k, *nin -= k;
    if (!to && !*nin) stream_end(s);
  }
}

// See rt_proc.h
HUZ_ABI int64_t huz_proc_run(const Str *words, int64_t count, const char *in, int64_t nin, int64_t ms, int64_t how) {
  huz_outside = 1;
  grow_drop(&taken[0]), grow_drop(&taken[1]);
  HANDLE h[3];
  const int64_t pid = start(words, count, how, h, true), deadline = until(ms);
  if (pid < 0) return -1;
  Stream s[3] = {{0}};
  for (int i = 0; i < 3; i++) {
    s[i].pipe = h[i];
    if (h[i]) s[i].o.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  }
  if (nin <= 0) stream_end(&s[0]);
  const HANDLE process = started(pid)->process;
  bool late = false;
  for (;;) {
    for (int i = 0; i < 3; i++) stream_go(&s[i], i ? &taken[i - 1] : NULL, &in, &nin);
    HANDLE all[4] = {process};
    DWORD n = 1;
    for (int i = 0; i < 3; i++)
      if (s[i].pipe) all[n++] = s[i].o.hEvent;
    const int64_t some = left(deadline);
    const DWORD r = WaitForMultipleObjects(n, all, FALSE, some < 0 ? 0xffffffff : (DWORD)some);
    if (r == WAIT_OBJECT_0) break;
    if (r != WAIT_TIMEOUT || left(deadline)) continue;
    late = TerminateProcess(process, 137);
    WaitForSingleObject(process, 10000);
    break;
  }
  for (int i = 1; i < 3; i++) stream_go(&s[i], &taken[i - 1], NULL, NULL); // what is still there
  for (int i = 0; i < 3; i++) stream_end(&s[i]);
  const int64_t code = ended_with(started(pid));
  return late ? -2 : code;
}

HUZ_ABI HuzPN huz_proc_taken(int64_t which) { return grow_end(&taken[which]); }
