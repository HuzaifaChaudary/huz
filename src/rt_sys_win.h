// rt_sys_win.h - part of rt_sys.h: the same functions for Windows. Texts are UTF-8 in huz and UTF-16 there; in paths huz
// has / between the folders, and Windows \.

static int64_t win_code(DWORD code) { // as errno has it
  switch (code) {
  case ERROR_FILE_NOT_FOUND:
  case ERROR_PATH_NOT_FOUND:
  case ERROR_INVALID_DRIVE:
  case ERROR_BAD_NETPATH:
  case ERROR_BAD_NET_NAME:
  case ERROR_BAD_PATHNAME: return -ENOENT;
  case ERROR_ACCESS_DENIED:
  case ERROR_PRIVILEGE_NOT_HELD:
  case ERROR_ELEVATION_REQUIRED: return -EACCES;
  case ERROR_SHARING_VIOLATION:
  case ERROR_LOCK_VIOLATION:
  case ERROR_BUSY: return -EBUSY;
  case ERROR_FILE_EXISTS:
  case ERROR_ALREADY_EXISTS: return -EEXIST;
  case ERROR_DIRECTORY: return -ENOTDIR;
  case ERROR_DIR_NOT_EMPTY: return -ENOTEMPTY;
  case ERROR_DISK_FULL:
  case ERROR_HANDLE_DISK_FULL: return -ENOSPC;
  case ERROR_WRITE_PROTECT: return -EROFS;
  case ERROR_TOO_MANY_OPEN_FILES: return -EMFILE;
  case ERROR_FILENAME_EXCED_RANGE: return -ENAMETOOLONG;
  case ERROR_CANT_RESOLVE_FILENAME: return -ELOOP;
  case ERROR_NOT_SAME_DEVICE: return -EXDEV;
  case ERROR_NOT_READY:
  case ERROR_CRC:
  case ERROR_GEN_FAILURE:
  case ERROR_IO_DEVICE: return -EIO;
  case ERROR_INVALID_NAME:
  case ERROR_INVALID_PARAMETER:
  case ERROR_NOT_A_REPARSE_POINT: return -EINVAL;
  case ERROR_INVALID_FUNCTION:
  case ERROR_NOT_SUPPORTED: return -ENOSYS;
  case ERROR_NOT_ENOUGH_MEMORY:
  case ERROR_OUTOFMEMORY: return -ENOMEM;
  case ERROR_INVALID_HANDLE: return -EBADF;
  case ERROR_BAD_EXE_FORMAT:
  case ERROR_EXE_MACHINE_TYPE_MISMATCH: return -ENOEXEC;
  case ERROR_BROKEN_PIPE:
  case ERROR_NO_DATA:
  case ERROR_PIPE_NOT_CONNECTED: return -EPIPE;
  default: return -(int64_t)(OTHER_CODES + code);
  }
}

static int64_t win_error(void) { return win_code(GetLastError()); }

// ---------------------------------------------------------------- texts
static void grow_wide(Grow *g, const wchar_t *s, int64_t n) {
  while (n > 0) {
    int some = n < 4096 ? (int)n : 4096;
    if (some < n && s[some - 1] >= 0xd800 && s[some - 1] < 0xdc00)
      some--; // the two halves of a character stay together
    char *room = grow_room(g, 3ll * some);
    g->n += WideCharToMultiByte(CP_UTF8, 0, s, some, room, 3 * some, NULL, NULL);
    s += some, n -= some;
  }
}

static HuzPN path_text(const wchar_t *s, int64_t n) {
  Grow g = {0};
  grow_wide(&g, s, n);
  for (int64_t i = 0; i < g.n; i++)
    if (g.p[i] == '\\') g.p[i] = '/';
  return grow_end(&g);
}

// UTF-16 with a zero behind it, to be given back with huz_free(result, *size). Bytes that are no UTF-8 become U+FFFD
static wchar_t *wide_of(const char *p, int64_t n, int64_t *size) {
  *size = (n + 1) * (int64_t)sizeof(wchar_t);
  wchar_t *to = huz_alloc(*size);
  int64_t at = 0;
  for (int64_t i = 0; i < n;) {
    int64_t some = n - i < 1 << 20 ? n - i : 1 << 20;
    while (some < n - i && some > 1 && ((uint8_t)p[i + some] & 0xc0) == 0x80) some--;
    at += MultiByteToWideChar(CP_UTF8, 0, p + i, (int)some, to + at, (int)(n - at));
    i += some;
  }
  to[at] = 0;
  return to;
}

static int64_t wide_len(const wchar_t *s) {
  int64_t n = 0;
  while (s[n]) n++;
  return n;
}

// ---------------------------------------------------------------- paths
enum { PATH_UNITS = 4096 };

typedef struct {
  wchar_t s[PATH_UNITS];
} Path;

static bool path_of(Path *to, const char *p, int64_t n, const char *what) { // false after it has called failed
  static const wchar_t LONG_PATH[] = L"\\\\?\\", LONG_SHARE[] = L"\\\\?\\UNC\\";
  if (!n) return refused(what, p, n, "the name is empty") == 0;
  if (memchr(p, 0, (size_t)n)) return refused(what, p, n, "a name cannot contain a zero byte") == 0;
  if (n >= PATH_UNITS - 16) return failed(what, p, n, -ENAMETOOLONG) == 0;
  const int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, (int)n, to->s, PATH_UNITS - 16);
  if (!units) return refused(what, p, n, "the name is not UTF-8") == 0;
  to->s[units] = 0;
  for (int i = 0; i < units; i++)
    if (to->s[i] == '/') to->s[i] = '\\';
  // Without a prefix Windows takes only 260 characters, counted from the drive on.
  const bool share = to->s[0] == '\\' && to->s[1] == '\\';
  const DWORD front = share || to->s[1] == ':' ? 0 : GetCurrentDirectoryW(0, NULL);
  if (units + (int)front < 240 || (share && to->s[2] == '?')) return true;
  wchar_t full[PATH_UNITS];
  const DWORD all = GetFullPathNameW(to->s, PATH_UNITS - 16, full, NULL);
  if (!all || all >= PATH_UNITS - 16) return failed(what, p, n, -ENAMETOOLONG) == 0;
  const int cut = full[0] == '\\' && full[1] == '\\' ? 2 : 0, k = cut ? 8 : 4; // \\server\share
  memcpy(to->s, cut ? LONG_SHARE : LONG_PATH, (size_t)k * sizeof(wchar_t));
  memcpy(to->s + k, full + cut, ((size_t)all - (size_t)cut + 1) * sizeof(wchar_t));
  return true;
}

static HuzPN plain_path(const wchar_t *s, int64_t n) { // without the prefix of long paths
  if (n >= 8 && !memcmp(s, L"\\\\?\\UNC\\", 8 * sizeof *s)) {
    const HuzPN r = path_text(s + 6, n - 6); // C\server\share
    *(char *)r.p = '/';
    return r;
  }
  return n >= 4 && !memcmp(s, L"\\\\?\\", 4 * sizeof *s) ? path_text(s + 4, n - 4) : path_text(s, n);
}

// ---------------------------------------------------------------- handles
static void shut(HANDLE h) {
  if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

// A pipe: h[0] to read from, h[1] to write to. h[ours] is for this program, the other one is for a program that is started.
// aside: reading and writing with ours can be waited for together with other things, and only that way.
static int64_t make_pipe(HANDLE *h, int ours, bool aside) {
  static volatile LONG number;
  wchar_t name[40] = L"\\\\.\\pipe\\huz-";
  int n = 13;
  const uint64_t id = (uint64_t)GetCurrentProcessId() << 32 | (uint32_t)InterlockedIncrement(&number);
  for (int i = 60; i >= 0; i -= 4) name[n++] = L"0123456789abcdef"[id >> i & 15];
  name[n] = 0;
  SECURITY_ATTRIBUTES give = {sizeof give, NULL, TRUE}; // a program that is started may get it
  h[ours] = CreateNamedPipeW(name,
                             (ours ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND) | FILE_FLAG_FIRST_PIPE_INSTANCE |
                                 (aside ? FILE_FLAG_OVERLAPPED : 0),
                             PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 0, NULL);
  if (h[ours] == INVALID_HANDLE_VALUE) return win_error();
  h[!ours] = CreateFileW(name, ours ? GENERIC_READ : GENERIC_WRITE, 0, &give, OPEN_EXISTING, 0, NULL);
  if (h[!ours] != INVALID_HANDLE_VALUE) return 0;
  const int64_t r = win_error();
  shut(h[ours]);
  return r;
}

// ---------------------------------------------------------------- Ctrl-C
// As on the other systems: the first question whether the program shall stop changes what Ctrl-C does. It then ends one
// wait, or a call that reads, and the second one ends the program. Windows calls on_stop in a thread of its own.
static volatile LONG stop_came, stop_reading;
static HANDLE stop_event, stop_thread; // the thread that has asked

static BOOL WINAPI on_stop(DWORD what) {
  const bool keys = what == CTRL_C_EVENT || what == CTRL_BREAK_EVENT;
  if (InterlockedExchange(&stop_came, 1) && keys) return FALSE;
  SetEvent(stop_event);
  while (stop_reading) {
    CancelSynchronousIo(stop_thread);
    Sleep(1);
  }
  if (!keys) Sleep(10000); // the window is closed: the program ends when this returns, or after 5 seconds
  return TRUE;
}

static bool stop_news(void) { // has Ctrl-C come and no wait has ended for it yet?
  return stop_event && WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0;
}

HUZ_ABI int64_t huz_os_stopped(void) {
  huz_outside = 1;
  if (!stop_event) {
    HANDLE e = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!e) return 0;
    stop_thread = OpenThread(THREAD_TERMINATE, FALSE, GetCurrentThreadId());
    stop_event = e;
    SetConsoleCtrlHandler(on_stop, TRUE);
  }
  if (stop_came) stop_news(); // it has been told
  return stop_came;
}

// ---------------------------------------------------------------- waiting
// 1: the object is there, such as the end of a program. 0: the time is up, or Ctrl-C came
static int64_t wait_object(HANDLE h, int64_t deadline) {
  HANDLE all[2];
  DWORD n = 0;
  if (h) all[n++] = h;
  if (stop_event) all[n++] = stop_event;
  for (;;) {
    const int64_t ms = left(deadline);
    const DWORD some = ms < 0 ? 0xffffffff : (DWORD)ms;
    if (!n) {
      Sleep(some);
    } else {
      const DWORD r = WaitForMultipleObjects(n, all, FALSE, some);
      if (r == WAIT_FAILED) return win_error();
      if (r != WAIT_TIMEOUT) return h && r == WAIT_OBJECT_0;
    }
    if (ms >= 0 && !left(deadline)) return 0;
  }
}

static bool rest_until(int64_t deadline) { // false: Ctrl-C came. Sleep alone is exact only to 16 ms
  const int64_t ns = deadline - sys_clock();
  if (ns <= 0) return !stop_news();
  HANDLE timer = CreateWaitableTimerExW(NULL, NULL, 2 /* high resolution, since Windows 10 1803 */, TIMER_ALL_ACCESS);
  LARGE_INTEGER due = {.QuadPart = -(ns / 100 + 1)};
  bool r;
  if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE))
    r = wait_object(timer, INT64_MAX) != 0;
  else
    r = wait_object(NULL, deadline) != 0 || sys_clock() >= deadline;
  shut(timer);
  return r;
}
