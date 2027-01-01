// rt_files_win.h - part of rt_files.h: the same functions for Windows.
enum {
  SHARE_ALL = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE
}; // files that are open can be renamed and deleted

static bool is_link(DWORD attributes, DWORD tag) {
  return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
         (tag == IO_REPARSE_TAG_SYMLINK || tag == IO_REPARSE_TAG_MOUNT_POINT);
}

static bool is_folder(DWORD attributes) {
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

// Opens a file or folder only to ask or change something about it. link: the link itself
static HANDLE open_about(const wchar_t *path, DWORD access, bool link) {
  return CreateFileW(path, access, SHARE_ALL, NULL, OPEN_EXISTING,
                     FILE_FLAG_BACKUP_SEMANTICS | (link ? FILE_FLAG_OPEN_REPARSE_POINT : 0), NULL);
}

static DWORD attributes_of(const wchar_t *path) { // of what a link leads to. INVALID_FILE_ATTRIBUTES: nothing is there
  const DWORD a = GetFileAttributesW(path);
  if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_REPARSE_POINT)) return a;
  BY_HANDLE_FILE_INFORMATION all;
  const HANDLE h = open_about(path, 0, false);
  const bool ok = h != INVALID_HANDLE_VALUE && GetFileInformationByHandle(h, &all);
  shut(h);
  return ok ? all.dwFileAttributes : INVALID_FILE_ATTRIBUTES;
}

// ---------------------------------------------------------------- open files
static HANDLE open_file(const wchar_t *path, int64_t how) { // INVALID_HANDLE_VALUE with the reason in GetLastError
  static const DWORD ACCESS[] = {GENERIC_READ, GENERIC_WRITE, FILE_GENERIC_WRITE & ~(DWORD)FILE_WRITE_DATA,
                                 GENERIC_READ | GENERIC_WRITE, GENERIC_READ | GENERIC_WRITE};
  static const DWORD WHEN[] = {OPEN_EXISTING, OPEN_ALWAYS, OPEN_ALWAYS, OPEN_ALWAYS, CREATE_NEW};
  HANDLE h = CreateFileW(path, ACCESS[how & 7], SHARE_ALL, NULL, WHEN[how & 7], FILE_ATTRIBUTE_NORMAL, NULL);
  if (h != INVALID_HANDLE_VALUE && (how & 7) == F_WRITE) SetEndOfFile(h); // what was in it
  return h;
}

static int64_t open_error(const wchar_t *path) { // Windows says of a folder only that it is not allowed
  const int64_t r = win_error();
  return r == -EACCES && is_folder(attributes_of(path)) ? -EISDIR : r;
}

HUZ_ABI int64_t huz_file_open(const char *p, int64_t n, int64_t how) {
  static const char WHAT[] = "cannot open";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return -1;
  const HANDLE h = open_file(path.s, how);
  return h == INVALID_HANDLE_VALUE ? failed(WHAT, p, n, open_error(path.s)) : (int64_t)(intptr_t)h;
}

HUZ_ABI int64_t huz_file_close(int64_t h) {
  huz_outside = 1;
  return CloseHandle(sys_handle(h)) ? 1 : failed("cannot close a file", "", 0, win_error());
}

// What somebody has typed. Windows gives it in UTF-16; asked for bytes, it loses all letters but those of English
static int64_t read_typed(HANDLE h, char *p, int64_t most) {
  wchar_t s[8193];
  DWORD n = 0, half = 0;
  if (!ReadConsoleW(h, s, most / 3 < 8192 ? (DWORD)(most / 3) : 8192, &n, NULL)) return win_error();
  if (!n || s[0] == 26) return 0; // Ctrl-C or Ctrl-Z
  if (s[n - 1] >= 0xd800 && s[n - 1] < 0xdc00 && ReadConsoleW(h, s + n, 1, &half, NULL)) n += half;
  return WideCharToMultiByte(CP_UTF8, 0, s, (int)n, p, most < 1 << 30 ? (int)most : 1 << 30, NULL, NULL);
}

// Reads up to `most` bytes behind the n bytes of a list that has room for them. Gives how many, 0 at the end
HUZ_ABI int64_t huz_file_read(int64_t fd, char *p, int64_t n, int64_t most, int64_t place) {
  huz_outside = 1;
  const HANDLE h = sys_handle(fd);
  const DWORD some = most < 1 << 30 ? (DWORD)most : 1u << 30;
  DWORD k = 0;
  int64_t r;
  if (place >= 0) {
    OVERLAPPED o = {.Offset = (DWORD)place, .OffsetHigh = (DWORD)(place >> 32)};
    r = ReadFile(h, p + n, some, &k, &o) ? k : GetLastError() == ERROR_HANDLE_EOF ? 0 : win_error();
    return r < 0 ? failed("cannot read", "", 0, r) : r;
  }
  if (fd == 0) huz_rt_flush();
  InterlockedExchange(&stop_reading, 1); // from here on Ctrl-C ends the call
  if (stop_news()) {
    r = 0;
  } else if (fd == 0 && is_console(h)) {
    r = read_typed(h, p + n, most);
  } else {
    r = ReadFile(h, p + n, some, &k, NULL) ? k : win_error();
  }
  InterlockedExchange(&stop_reading, 0);
  if (r == -EPIPE) return 0; // the other side has closed it
  if (r == -(int64_t)(OTHER_CODES + ERROR_OPERATION_ABORTED)) r = 0;
  if (r == 0 && stop_came) stop_news();
  return r < 0 ? failed("cannot read", "", 0, r) : r;
}

HUZ_ABI int64_t huz_file_write(int64_t fd, const char *p, int64_t n, int64_t place) { // all of it
  huz_outside = 1;
  if (fd == 1 || fd == 2) huz_rt_flush();
  while (n > 0) {
    OVERLAPPED o = {.Offset = (DWORD)place, .OffsetHigh = (DWORD)(place >> 32)};
    DWORD k = 0;
    if (!WriteFile(sys_handle(fd), p, n < 1 << 30 ? (DWORD)n : 1u << 30, &k, place >= 0 ? &o : NULL) || !k)
      return failed("cannot write", "", 0, win_error());
    if (place >= 0) place += k;
    p += k, n -= k;
  }
  return 1;
}

HUZ_ABI int64_t huz_file_size(int64_t h) {
  huz_outside = 1;
  LARGE_INTEGER n;
  return GetFileSizeEx(sys_handle(h), &n) ? n.QuadPart : failed("cannot tell the size of a file", "", 0, win_error());
}

HUZ_ABI int64_t huz_file_cut(int64_t h, int64_t size) { // or makes it longer, with zeros
  huz_outside = 1;
  FILE_END_OF_FILE_INFO end = {.EndOfFile = {.QuadPart = size}};
  return SetFileInformationByHandle(sys_handle(h), FileEndOfFileInfo, &end, sizeof end)
             ? 1
             : failed("cannot change the size of a file", "", 0, win_error());
}

HUZ_ABI int64_t huz_file_sync(int64_t h, int64_t sure) { // returns when the disk has it
  huz_outside = 1;
  (void)sure;
  return FlushFileBuffers(sys_handle(h)) ? 1 : failed("cannot store a file", "", 0, win_error());
}

// See rt_files.h. Windows lets nobody read or write what is locked, so the lock is on a byte that no file has
HUZ_ABI int64_t huz_file_lock(int64_t h, int64_t shared, int64_t ms) {
  huz_outside = 1;
  const int64_t deadline = until(ms);
  const DWORD how = LOCKFILE_FAIL_IMMEDIATELY | (shared ? 0 : LOCKFILE_EXCLUSIVE_LOCK);
  int64_t ns = 100000;
  for (;;) {
    OVERLAPPED o = {.Offset = 0xfffffffe, .OffsetHigh = 0x7fffffff};
    if (LockFileEx(sys_handle(h), how, 0, 1, 0, &o)) return 1;
    const DWORD code = GetLastError();
    if (code != ERROR_LOCK_VIOLATION && code != ERROR_IO_PENDING)
      return failed("cannot lock a file", "", 0, win_code(code));
    if (!nap(&ns, deadline)) return 0;
  }
}

// ---------------------------------------------------------------- about a path
// out: kind, size, when it was changed (ns since 1970), permissions. 0: there is nothing of this name
HUZ_ABI int64_t huz_file_info(const char *p, int64_t n, int64_t *out, int64_t nout, int64_t follow) {
  static const char WHAT[] = "cannot look at";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return -1;
  WIN32_FILE_ATTRIBUTE_DATA a;
  bool link = false;
  if (!GetFileAttributesExW(path.s, GetFileExInfoStandard, &a)) {
    const int64_t r = win_error();
    return failed(WHAT, p, n, r), r == -ENOENT ? 0 : -1;
  }
  if (a.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { // perhaps a link, perhaps something else
    BY_HANDLE_FILE_INFORMATION all;
    FILE_ATTRIBUTE_TAG_INFO tag = {0};
    HANDLE h = open_about(path.s, 0, true);
    if (h != INVALID_HANDLE_VALUE) GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof tag);
    link = is_link(a.dwFileAttributes, tag.ReparseTag);
    if (link && follow) {
      shut(h);
      h = open_about(path.s, 0, false), link = false;
      if (h == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(h, &all)) {
        const int64_t r = win_error();
        return shut(h), failed(WHAT, p, n, r), r == -ENOENT ? 0 : -1;
      }
      a.dwFileAttributes = all.dwFileAttributes, a.ftLastWriteTime = all.ftLastWriteTime;
      a.nFileSizeHigh = all.nFileSizeHigh, a.nFileSizeLow = all.nFileSizeLow;
    }
    shut(h);
  }
  const bool folder = a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
  const int64_t all[] = {link     ? K_LINK
                         : folder ? K_FOLDER
                                  : K_FILE,
                         (int64_t)((uint64_t)a.nFileSizeHigh << 32 | a.nFileSizeLow), ns_of(a.ftLastWriteTime),
                         folder                                         ? 0777
                         : a.dwFileAttributes & FILE_ATTRIBUTE_READONLY ? 0444
                                                                        : 0666};
  for (int64_t i = 0; i < 4 && i < nout; i++) out[i] = all[i];
  return 1;
}

// The names in a folder but for "." and "..", each as its kind, the name and a zero byte. n: the units of the path
static int64_t names_in(Path *path, int64_t n, Grow *to) {
  if (n + 3 > PATH_UNITS) return -ENAMETOOLONG;
  int64_t at = n;
  if (path->s[n - 1] != '\\' && path->s[n - 1] != ':') path->s[at++] = '\\';
  path->s[at] = '*', path->s[at + 1] = 0;
  WIN32_FIND_DATAW d;
  const HANDLE h =
      FindFirstFileExW(path->s, FindExInfoBasic, &d, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
  int64_t r = h == INVALID_HANDLE_VALUE ? win_error() : 0;
  path->s[n] = 0;
  if (r < 0) {
    const DWORD a = attributes_of(path->s);
    return r == -ENOENT && a != INVALID_FILE_ATTRIBUTES && !is_folder(a) ? -ENOTDIR : r;
  }
  do {
    const wchar_t *name = d.cFileName;
    if (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]))) continue;
    grow_text(to, is_link(d.dwFileAttributes, d.dwReserved0) ? "l" : is_folder(d.dwFileAttributes) ? "d" : "f");
    grow_wide(to, name, wide_len(name) + 1);
  } while (FindNextFileW(h, &d));
  const DWORD code = GetLastError();
  FindClose(h);
  return code == ERROR_NO_MORE_FILES ? 0 : win_code(code);
}

HUZ_ABI HuzPN huz_file_list(const char *p, int64_t n) {
  static const char WHAT[] = "cannot list the folder";
  huz_outside = 1;
  Path path;
  Grow g = {0};
  if (!path_of(&path, p, n, WHAT)) return (HuzPN){NULL, 0};
  const int64_t r = names_in(&path, wide_len(path.s), &g);
  if (r < 0) return grow_drop(&g), failed(WHAT, p, n, r), (HuzPN){NULL, 0};
  return grow_end(&g);
}

HUZ_ABI HuzPN huz_file_target(const char *p, int64_t n) { // where a link leads
  static const char WHAT[] = "cannot read the link";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return (HuzPN){NULL, 0};
  _Alignas(8) char room[MAXIMUM_REPARSE_DATA_BUFFER_SIZE];
  const HANDLE h = open_about(path.s, 0, true);
  DWORD k = 0;
  int64_t r = 0;
  if (h == INVALID_HANDLE_VALUE ||
      !DeviceIoControl(h, 0x900a8 /* FSCTL_GET_REPARSE_POINT */, NULL, 0, room, sizeof room, &k, NULL))
    r = win_error();
  shut(h);
  // the kind, two lengths of no interest, where the two names stand, for a link 4 bytes more, then the names
  const uint16_t *head = (const uint16_t *)(const void *)room;
  const DWORD tag = (DWORD)head[0] | (DWORD)head[1] << 16;
  if (r >= 0 && !is_link(FILE_ATTRIBUTE_REPARSE_POINT, tag)) r = -EINVAL;
  if (r < 0) return failed(WHAT, p, n, r), (HuzPN){NULL, 0};
  const int64_t names = tag == IO_REPARSE_TAG_SYMLINK ? 20 : 16;
  const uint16_t *at = head + 4; // of the real name: place, length; of the one to be shown: place, length
  const int which = at[3] ? 2 : 0;
  const wchar_t *s = (const wchar_t *)(const void *)(room + names + at[which]);
  int64_t units = at[which + 1] / 2;
  if (units >= 4 && !memcmp(s, L"\\??\\", 4 * sizeof *s)) s += 4, units -= 4;
  return plain_path(s, units);
}

HUZ_ABI HuzPN huz_file_real(const char *p, int64_t n) { // the whole path, without links, "." and ".."
  static const char WHAT[] = "cannot find";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return (HuzPN){NULL, 0};
  const HANDLE h = open_about(path.s, 0, false);
  wchar_t to[PATH_UNITS];
  const DWORD k = h == INVALID_HANDLE_VALUE ? 0 : GetFinalPathNameByHandleW(h, to, PATH_UNITS, 0);
  const int64_t r = k && k < PATH_UNITS ? 0 : win_error();
  shut(h);
  return r < 0 ? (failed(WHAT, p, n, r), (HuzPN){NULL, 0}) : plain_path(to, k);
}

HUZ_ABI int64_t huz_file_space(const char *p, int64_t n) { // bytes that are free on its disk
  static const char WHAT[] = "cannot look at the disk of";
  huz_outside = 1;
  Path path;
  ULARGE_INTEGER some;
  if (!path_of(&path, p, n, WHAT)) return -1;
  const int64_t units = wide_len(path.s);
  if (!is_folder(attributes_of(path.s))) // a file: its folder
    for (int64_t i = units; i-- > 0;)
      if (path.s[i] == '\\' || !i) {
        if (GetFileAttributesW(path.s) == INVALID_FILE_ATTRIBUTES) return failed(WHAT, p, n, win_error());
        path.s[i] = i ? '\\' : '.', path.s[i + 1] = 0;
        break;
      }
  return GetDiskFreeSpaceExW(path.s, &some, NULL, NULL) ? (int64_t)some.QuadPart : failed(WHAT, p, n, win_error());
}

HUZ_ABI int64_t huz_file_mode(const char *p, int64_t n,
                              int64_t mode) { // Windows only knows whether a file may be written
  static const char WHAT[] = "cannot change the permissions of";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return -1;
  const HANDLE h = open_about(path.s, FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, false);
  FILE_BASIC_INFO all;
  bool ok = h != INVALID_HANDLE_VALUE && GetFileInformationByHandleEx(h, FileBasicInfo, &all, sizeof all);
  if (ok && !is_folder(all.FileAttributes)) { // for a folder it has another meaning
    const DWORD rest = all.FileAttributes & ~(DWORD)FILE_ATTRIBUTE_READONLY;
    all = (FILE_BASIC_INFO){.FileAttributes =
                                mode & 0200 ? rest ? rest : FILE_ATTRIBUTE_NORMAL : rest | FILE_ATTRIBUTE_READONLY};
    ok = SetFileInformationByHandle(h, FileBasicInfo, &all, sizeof all); // times of 0 stay as they are
  }
  const int64_t r = ok ? 1 : win_error();
  shut(h);
  return ok ? 1 : failed(WHAT, p, n, r);
}

static bool touch(const wchar_t *path, int64_t steps) { // steps of 100 ns since 1601
  const FILETIME t = {.dwLowDateTime = (DWORD)steps, .dwHighDateTime = (DWORD)(steps >> 32)};
  const HANDLE h = open_about(path, FILE_WRITE_ATTRIBUTES, false);
  const bool ok = h != INVALID_HANDLE_VALUE && SetFileTime(h, NULL, NULL, &t);
  const DWORD code = GetLastError();
  shut(h);
  SetLastError(code);
  return ok;
}

HUZ_ABI int64_t huz_file_touch(const char *p, int64_t n, int64_t ns) { // when it was changed
  static const char WHAT[] = "cannot change the time of";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return -1;
  return touch(path.s, ns / 100 + 116444736000000000) ? 1 : failed(WHAT, p, n, win_error());
}

// ---------------------------------------------------------------- changing what is there
static int64_t make_folder(const wchar_t *path) { // 1, or 0 if it was there already
  if (CreateDirectoryW(path, NULL)) return 1;
  const int64_t r = win_error();
  return is_folder(attributes_of(path)) ? 0 : r;
}

HUZ_ABI int64_t huz_file_folder(const char *p, int64_t n) { // with those above it. 1, or 0 if it was there already
  static const char WHAT[] = "cannot make the folder";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return -1;
  const int64_t units = wide_len(path.s);
  int64_t r = make_folder(path.s);
  for (int64_t i = 1; r == -ENOENT && i < units; i++) {
    if (path.s[i] != '\\' || path.s[i - 1] == '\\' || path.s[i - 1] == ':' ||
        (path.s[0] == '\\' && path.s[1] == '\\' && i < 7))
      continue;
    path.s[i] = 0;
    const int64_t above = make_folder(path.s);
    path.s[i] = '\\';
    if (above == -EEXIST) return failed(WHAT, p, n, -ENOTDIR); // a file is in the way
    if (above < 0 && above != -EACCES) return failed(WHAT, p, n, above); // the name of a share can only be looked at
  }
  if (r == -ENOENT) r = make_folder(path.s);
  return r < 0 ? failed(WHAT, p, n, r) : r;
}

// Deletes a file, a link or an empty folder at once, also if it may not be written or is open somewhere: as on the other systems
static int64_t remove_one(const wchar_t *path) {
  struct {
    DWORD flags;
  } how = {1 | 2 | 16}; // delete, as POSIX has it, also if read-only: since Windows 10 1809

  const HANDLE h = open_about(path, DELETE, true);
  if (h == INVALID_HANDLE_VALUE) return win_error();
  const bool ok =
      SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)21 /* FileDispositionInfoEx */, &how, sizeof how);
  const int64_t r = ok ? 0 : win_error();
  shut(h);
  if (ok || (r != -EINVAL && r != -ENOSYS)) return r;
  const DWORD a = GetFileAttributesW(path); // another file system
  if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY))
    SetFileAttributesW(path, a & ~(DWORD)FILE_ATTRIBUTE_READONLY);
  return (a & FILE_ATTRIBUTE_DIRECTORY ? RemoveDirectoryW(path) : DeleteFileW(path)) ? 0 : win_error();
}

// Deletes a path, and if it is a folder everything in it. Links are deleted, not followed. n: the units of the path. After
// a failure the path is the one that could not be deleted.
static int64_t remove_tree(Path *path, int64_t n) {
  int64_t r = remove_one(path->s);
  if (r != -ENOTEMPTY) return r;
  Grow g = {0};
  r = names_in(path, n, &g);
  for (int64_t i = 0; r >= 0 && i < g.n; i += (int64_t)strlen(g.p + i) + 1) {
    const char *below = g.p + i + 1;
    const int units = MultiByteToWideChar(CP_UTF8, 0, below, -1, path->s + n + 1, (int)(PATH_UNITS - n - 1));
    if (!units) {
      r = -ENAMETOOLONG;
      break;
    }
    path->s[n] = '\\';
    r = remove_tree(path, n + units);
    if (r >= 0) path->s[n] = 0;
  }
  grow_drop(&g);
  return r < 0 ? r : remove_one(path->s);
}

HUZ_ABI int64_t huz_file_remove(const char *p, int64_t n, int64_t all) { // see rt_files.h
  static const char WHAT[] = "cannot delete";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return -1;
  if (all && whole_disk(p, n)) return refused(WHAT, p, n, "this is the whole disk");
  int64_t units = wide_len(path.s);
  while (units > 3 && path.s[units - 1] == '\\' && path.s[units - 2] != ':') path.s[--units] = 0;
  const int64_t r = all ? remove_tree(&path, units) : remove_one(path.s);
  if (r >= 0) return 1;
  if (!all) return failed(WHAT, p, n, r);
  const HuzPN at = plain_path(path.s, wide_len(path.s));
  failed(WHAT, at.p, at.n, r);
  huz_free(at.p, at.n);
  return -1;
}

static bool posix_rename(const wchar_t *from,
                         const wchar_t *to) { // also over a file that is open somewhere or read-only

  struct {
    DWORD flags;
    HANDLE root;
    DWORD size;
    wchar_t name[PATH_UNITS];
  } how = {.flags = 1 | 2 | 64}; // replace, as POSIX has it, also if read-only

  wchar_t full[PATH_UNITS];
  const DWORD n = GetFullPathNameW(to, PATH_UNITS, full, NULL);
  const HANDLE h = open_about(from, DELETE | SYNCHRONIZE, true);
  if (h == INVALID_HANDLE_VALUE || !n || n >= PATH_UNITS) return shut(h), false;
  memcpy(how.name, full, (n + 1) * sizeof(wchar_t));
  how.size = n * (DWORD)sizeof(wchar_t);
  const bool ok = SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)22 /* FileRenameInfoEx */, &how, sizeof how);
  shut(h);
  return ok;
}

HUZ_ABI int64_t huz_file_rename(const char *p, int64_t n, const char *to,
                                int64_t m) { // -2: the new place is on another disk
  static const char WHAT[] = "cannot rename";
  huz_outside = 1;
  Path a, b;
  if (!path_of(&a, p, n, WHAT) || !path_of(&b, to, m, "cannot rename to")) return -1;
  int64_t r;
  for (int i = 0;; i++) {
    if (MoveFileExW(a.s, b.s, MOVEFILE_REPLACE_EXISTING)) return 1;
    r = win_error();
    if (r != -EACCES && r != -EBUSY) break;
    const DWORD is = GetFileAttributesW(a.s), there = GetFileAttributesW(b.s);
    if (is_folder(there)) {
      r = is_folder(is) ? -EEXIST : -EISDIR;
      break;
    }
    if (posix_rename(a.s, b.s)) return 1;
    if (i == 10) break; // search engines and virus scanners hold new files for some milliseconds
    Sleep(10);
  }
  return failed(WHAT, p, n, r), r == -EXDEV ? -2 : -1;
}

static bool same_file(const wchar_t *a, const wchar_t *b) {
  BY_HANDLE_FILE_INFORMATION x, y;
  const HANDLE h = open_about(a, 0, false), k = open_about(b, 0, false);
  const bool both = h != INVALID_HANDLE_VALUE && k != INVALID_HANDLE_VALUE && GetFileInformationByHandle(h, &x) &&
                    GetFileInformationByHandle(k, &y);
  shut(h), shut(k);
  return both && x.dwVolumeSerialNumber == y.dwVolumeSerialNumber && x.nFileIndexLow == y.nFileIndexLow &&
         x.nFileIndexHigh == y.nFileIndexHigh;
}

HUZ_ABI int64_t huz_file_copy(const char *p, int64_t n, const char *to,
                              int64_t m) { // what is in it, and whether it may be written
  static const char WHAT[] = "cannot copy", WHERE[] = "cannot copy to";
  huz_outside = 1;
  Path a, b;
  if (!path_of(&a, p, n, WHAT) || !path_of(&b, to, m, WHERE)) return -1;
  const DWORD is = attributes_of(a.s), there = attributes_of(b.s);
  if (is == INVALID_FILE_ATTRIBUTES) return failed(WHAT, p, n, win_error());
  if (is_folder(is)) return failed(WHAT, p, n, -EISDIR);
  if (is_folder(there)) return failed(WHERE, to, m, -EISDIR);
  if (there != INVALID_FILE_ATTRIBUTES && same_file(a.s, b.s)) return refused(WHERE, to, m, "it is the same file");
  if (!CopyFileExW(a.s, b.s, NULL, NULL, NULL, 0)) return failed(WHERE, to, m, win_error());
  FILETIME now; // the copy is new, as on the other systems
  GetSystemTimePreciseAsFileTime(&now);
  const bool closed = is & FILE_ATTRIBUTE_READONLY;
  if (closed) SetFileAttributesW(b.s, FILE_ATTRIBUTE_NORMAL);
  touch(b.s, (int64_t)((uint64_t)now.dwHighDateTime << 32 | now.dwLowDateTime));
  if (closed) SetFileAttributesW(b.s, FILE_ATTRIBUTE_READONLY);
  return 1;
}

HUZ_ABI int64_t huz_file_link(const char *p, int64_t n, const char *at, int64_t m,
                              int64_t hard) { // at becomes a link to p
  static const char WHAT[] = "cannot make the link";
  huz_outside = 1;
  Path a, b;
  if (!path_of(&a, p, n, WHAT) || !path_of(&b, at, m, WHAT)) return -1;
  if (hard) {
    wchar_t real[PATH_UNITS]; // of the file itself and not of a link to it
    const HANDLE h = open_about(a.s, 0, false);
    const DWORD k = h == INVALID_HANDLE_VALUE ? 0 : GetFinalPathNameByHandleW(h, real, PATH_UNITS, 0);
    int64_t r = k && k < PATH_UNITS ? 0 : win_error();
    shut(h);
    if (r >= 0 && !CreateHardLinkW(b.s, real, NULL)) r = win_error();
    return r < 0 ? failed(WHAT, at, m, r) : 1;
  }
  wchar_t
      full[2 *
           PATH_UNITS]; // a link to a folder is another kind of link, so look at what it leads to, seen from the link
  const int64_t na = wide_len(a.s);
  int64_t k = 0;
  if (a.s[0] != '\\' && a.s[1] != ':') {
    k = wide_len(b.s);
    while (k > 0 && b.s[k - 1] != '\\') k--;
    memcpy(full, b.s, (size_t)k * sizeof *full);
  }
  memcpy(full + k, a.s, (size_t)(na + 1) * sizeof *full);
  const DWORD how =
      (is_folder(attributes_of(full)) ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0) | 2 /* also without special rights */;
  if (CreateSymbolicLinkW(b.s, a.s, how) ||
      (GetLastError() == ERROR_INVALID_PARAMETER && CreateSymbolicLinkW(b.s, a.s, how & 1)))
    return 1;
  const DWORD code = GetLastError();
  return code == ERROR_PRIVILEGE_NOT_HELD
             ? refused(WHAT, at, m, "Windows allows it only in developer mode or to administrators")
             : failed(WHAT, at, m, win_code(code));
}
