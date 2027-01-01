// rt_files.h - part of rt.c in the larger runtime, for lib/files.huz and lib/input.huz: files and folders.
//
// A handle is what the system calls it, with 0, 1 and 2 for the input, the output and the error output. A place is a
// number of bytes from the start of the file, or -1: where the last reading or writing has stopped.

enum { F_READ, F_WRITE, F_APPEND, F_CHANGE, F_NEW, F_PRIVATE = 8 }; // file_open; private: nobody else may read it

enum { K_FILE = 1, K_FOLDER, K_LINK, K_OTHER }; // file_info, as the letters f, d, l, o in file_list

// Is it "/" or "C:/"? Nobody wants to delete that, but a path that was put together from an empty text looks like it
static bool whole_disk(const char *p, int64_t n) {
  if (n > 2 && p[1] == ':') p += 2, n -= 2;
  int64_t i = 0;
  while (i < n && (p[i] == '/' || p[i] == '\\' || p[i] == '.')) i++;
  return i == n && *p != '.';
}

#ifdef _WIN32
#include "rt_files_win.h"
#else
#ifdef __linux__
#include <sys/statfs.h>
#include <sys/file.h>
#else
#include <copyfile.h>
#include <dirent.h>
#include <sys/clonefile.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/param.h>
#endif

static int64_t stat_at(int64_t dir, const char *name, struct stat *st, bool follow) {
#ifdef __linux__
  return CALL(newfstatat, dir, name, st, follow ? 0 : AT_SYMLINK_NOFOLLOW);
#else
  return CALL(fstatat, (int)dir, name, st, follow ? 0 : AT_SYMLINK_NOFOLLOW);
#endif
}

static int64_t kind_of(mode_t mode) {
  return S_ISREG(mode) ? K_FILE : S_ISDIR(mode) ? K_FOLDER : S_ISLNK(mode) ? K_LINK : K_OTHER;
}

// ---------------------------------------------------------------- open files
static int64_t open_file(const char *path, int64_t how) {
  static const int FLAGS[] = {O_RDONLY, O_WRONLY | O_CREAT | O_TRUNC, O_WRONLY | O_CREAT | O_APPEND, O_RDWR | O_CREAT,
                              O_RDWR | O_CREAT | O_EXCL};
  const int flags = FLAGS[how & 7] | O_CLOEXEC | O_NOCTTY;
  return HANDLE_OF(CALL(openat, AT_FDCWD, path, flags, how & F_PRIVATE ? 0600 : 0666));
}

HUZ_ABI int64_t huz_file_open(const char *p, int64_t n, int64_t how) {
  static const char WHAT[] = "cannot open";
  huz_outside = 1;
  Path path;
  struct stat st;
  if (!path_of(&path, p, n, WHAT)) return -1;
  const int64_t h = open_file(path.s, how);
  if (h < 0) return failed(WHAT, p, n, h);
  if (how == F_READ && CALL(fstat, (int)h, &st) >= 0 && S_ISDIR(st.st_mode))
    return shut(h), failed(WHAT, p, n, -EISDIR);
  return h;
}

HUZ_ABI int64_t huz_file_close(int64_t h) { // less than 0: what was written has not been stored
  huz_outside = 1;
  const int64_t r = CALL(close, (int)h);
  return r < 0 && r != -EINTR ? failed("cannot close a file", "", 0, r) : 1;
}

// Reads up to `most` bytes behind the n bytes of a list that has room for them. Gives how many, 0 at the end
HUZ_ABI int64_t huz_file_read(int64_t h, char *p, int64_t n, int64_t most, int64_t place) {
  huz_outside = 1;
  int64_t r;
  const size_t some = most < 1 << 30 ? (size_t)most : 1 << 30;
  if (place < 0) {
    if (h == 0) huz_rt_flush();
    if (stop_pipe[0] >= 0 && wait_for(h, false, INT64_MAX) == 0) return 0; // after Ctrl-C the input is at its end
    r = AGAIN(CALL(read, (int)h, p + n, some));
  } else {
#ifdef __linux__
    r = AGAIN(CALL(pread64, h, p + n, some, place));
#else
    r = AGAIN(CALL(pread, (int)h, p + n, some, place));
#endif
  }
  return r < 0 ? failed("cannot read", "", 0, r) : r;
}

HUZ_ABI int64_t huz_file_write(int64_t h, const char *p, int64_t n,
                               int64_t place) { // all of it. -2 as the place: to a program
  huz_outside = 1;
  if (h == 1 || h == 2) huz_rt_flush();
  while (n > 0) {
    const size_t some = n < 1 << 30 ? (size_t)n : 1 << 30;
    int64_t r;
    if (place == -2) {
      r = pipe_write(h, p, (int64_t)some);
    } else if (place < 0) {
      r = AGAIN(CALL(write, (int)h, p, some));
    } else {
#ifdef __linux__
      r = AGAIN(CALL(pwrite64, h, p, some, place));
#else
      r = AGAIN(CALL(pwrite, (int)h, p, some, place));
#endif
      place += r > 0 ? r : 0;
    }
    if (r == 0) r = -EIO;
    if (r < 0) return failed("cannot write", "", 0, r);
    p += r, n -= r;
  }
  return 1;
}

HUZ_ABI int64_t huz_file_size(int64_t h) {
  huz_outside = 1;
  struct stat st;
  const int64_t r = CALL(fstat, (int)h, &st);
  return r < 0 ? failed("cannot tell the size of a file", "", 0, r) : st.st_size;
}

HUZ_ABI int64_t huz_file_cut(int64_t h, int64_t size) { // or makes it longer, with zeros
  huz_outside = 1;
  const int64_t r = AGAIN(CALL(ftruncate, (int)h, size));
  return r < 0 ? failed("cannot change the size of a file", "", 0, r) : 1;
}

// Returns when the disk has it. Not `sure`: when nothing that is written later can reach the disk before it, which is
// enough to replace a file, and much faster on a Mac
HUZ_ABI int64_t huz_file_sync(int64_t h, int64_t sure) {
  huz_outside = 1;
#ifdef __APPLE__
  int64_t r = CALL(fcntl, (int)h, sure ? F_FULLFSYNC : F_BARRIERFSYNC);
  if (r < 0) r = AGAIN(CALL(fsync, (int)h)); // a disk that does not know the better ones
#else
  (void)sure;
  const int64_t r = AGAIN(CALL(fsync, h));
#endif
  return r < 0 ? failed("cannot store a file", "", 0, r) : 1;
}

// 1: this program has it now, until the handle is closed. 0: another one has it, also after `ms` milliseconds
HUZ_ABI int64_t huz_file_lock(int64_t h, int64_t shared, int64_t ms) {
  huz_outside = 1;
  const int64_t deadline = until(ms);
  int64_t ns = 100000;
  for (;;) {
    const int64_t r = CALL(flock, (int)h, (shared ? LOCK_SH : LOCK_EX) | LOCK_NB);
    if (r >= 0) return 1;
    if (r != -EAGAIN && r != -EINTR) return failed("cannot lock a file", "", 0, r);
    if (!nap(&ns, deadline)) return 0;
  }
}

// ---------------------------------------------------------------- about a path
// out: kind, size, when it was changed (ns since 1970), permissions. 0: there is nothing of this name
HUZ_ABI int64_t huz_file_info(const char *p, int64_t n, int64_t *out, int64_t nout, int64_t follow) {
  static const char WHAT[] = "cannot look at";
  huz_outside = 1;
  Path path;
  struct stat st;
  if (!path_of(&path, p, n, WHAT)) return -1;
  const int64_t r = stat_at(AT_FDCWD, path.s, &st, follow);
  if (r < 0) return failed(WHAT, p, n, r), r == -ENOENT || r == -ENOTDIR ? 0 : -1;
#ifdef __APPLE__
  const struct timespec changed = st.st_mtimespec;
#else
  const struct timespec changed = st.st_mtim;
#endif
  const int64_t all[] = {kind_of(st.st_mode), st.st_size, changed.tv_sec * 1000000000ll + changed.tv_nsec,
                         st.st_mode & 07777};
  for (int64_t i = 0; i < 4 && i < nout; i++) out[i] = all[i];
  return 1;
}

// The names in an open folder but for "." and "..", each as its kind, the name and a zero byte
static int64_t names_in(int64_t dir, Grow *to) {
#ifdef __linux__
  typedef struct {
    uint64_t number;
    int64_t next;
    uint16_t size;
    uint8_t type;
    char name[];
  } Entry;

  _Alignas(8) char some[32768];
  for (;;) {
    const int64_t r = CALL(getdents64, dir, some, sizeof some);
    if (r <= 0) return r;
    for (int64_t i = 0; i < r;) {
      const Entry *e = (const Entry *)(const void *)(some + i);
      const char *name = e->name;
      int type = e->type;
      i += e->size;
#else
  DIR *d = fdopendir(dup((int)dir)); // closedir closes the copy
  if (!d) return -errno;
  for (;;) {
    errno = 0;
    const struct dirent *e = readdir(d);
    if (!e) {
      const int64_t r = -errno;
      closedir(d);
      return r;
    }
    {
      const char *name = e->d_name;
      int type = e->d_type;
#endif
      if (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]))) continue;
      struct stat st;
      if (!type && stat_at(dir, name, &st, false) >= 0)
        type = st.st_mode >> 12 & 15; // DT_ and S_IF are the same numbers
      grow_text(to, type == 8 ? "f" : type == 4 ? "d" : type == 10 ? "l" : "o");
      grow_add(to, name, (int64_t)strlen(name) + 1);
    }
  }
}

static int64_t open_folder(int64_t dir, const char *name, bool follow) {
  return HANDLE_OF(CALL(openat, (int)dir, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | (follow ? 0 : O_NOFOLLOW)));
}

HUZ_ABI HuzPN huz_file_list(const char *p, int64_t n) {
  static const char WHAT[] = "cannot list the folder";
  huz_outside = 1;
  Path path;
  Grow g = {0};
  if (!path_of(&path, p, n, WHAT)) return (HuzPN){NULL, 0};
  const int64_t h = open_folder(AT_FDCWD, path.s, true), r = h < 0 ? h : names_in(h, &g);
  shut(h);
  if (r < 0) return grow_drop(&g), failed(WHAT, p, n, r), (HuzPN){NULL, 0};
  return grow_end(&g);
}

HUZ_ABI HuzPN huz_file_target(const char *p, int64_t n) { // where a link leads
  static const char WHAT[] = "cannot read the link";
  huz_outside = 1;
  Path path, to;
  if (!path_of(&path, p, n, WHAT)) return (HuzPN){NULL, 0};
  const int64_t r = CALL(readlinkat, AT_FDCWD, path.s, to.s, sizeof to.s);
  return r < 0 ? (failed(WHAT, p, n, r), (HuzPN){NULL, 0}) : text_copy(to.s, r);
}

HUZ_ABI HuzPN huz_file_real(const char *p, int64_t n) { // the whole path, without links, "." and ".."
  static const char WHAT[] = "cannot find";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return (HuzPN){NULL, 0};
#ifdef __linux__
  Path to;
  char link[40] = "/proc/self/fd/";
  const int64_t h = HANDLE_OF(CALL(openat, AT_FDCWD, path.s, 010000000 | O_CLOEXEC)); // O_PATH: only to name it
  if (h < 0) return failed(WHAT, p, n, h), (HuzPN){NULL, 0};
  link[14 + huz_fmt_int(link + 14, h)] = 0;
  const int64_t r = CALL(readlinkat, AT_FDCWD, link, to.s, sizeof to.s);
  shut(h);
  return r < 0 ? (failed(WHAT, p, n, r), (HuzPN){NULL, 0}) : text_copy(to.s, r);
#else
  char *full = realpath(path.s, NULL);
  if (!full) return failed(WHAT, p, n, -errno), (HuzPN){NULL, 0};
  const HuzPN r = text_copy(full, (int64_t)strlen(full));
  free(full);
  return r;
#endif
}

HUZ_ABI int64_t huz_file_space(const char *p, int64_t n) { // bytes that are free on its disk
  static const char WHAT[] = "cannot look at the disk of";
  huz_outside = 1;
  Path path;
  struct statfs s;
  if (!path_of(&path, p, n, WHAT)) return -1;
  const int64_t r = CALL(statfs, path.s, &s);
  return r < 0 ? failed(WHAT, p, n, r) : (int64_t)s.f_bavail * (int64_t)s.f_bsize;
}

HUZ_ABI int64_t huz_file_mode(const char *p, int64_t n, int64_t mode) { // permissions, as in chmod
  static const char WHAT[] = "cannot change the permissions of";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return -1;
#ifdef __linux__
  const int64_t r = CALL(fchmodat, AT_FDCWD, path.s, mode & 07777);
#else
  const int64_t r = CALL(chmod, path.s, (mode_t)(mode & 07777));
#endif
  return r < 0 ? failed(WHAT, p, n, r) : 1;
}

HUZ_ABI int64_t huz_file_touch(const char *p, int64_t n, int64_t ns) { // when it was changed
  static const char WHAT[] = "cannot change the time of";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return -1;
  const int64_t part = (ns % 1000000000 + 1000000000) % 1000000000;
  const struct timespec t[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_sec = (ns - part) / 1000000000, .tv_nsec = part}};
  const int64_t r = CALL(utimensat, AT_FDCWD, path.s, t, 0);
  return r < 0 ? failed(WHAT, p, n, r) : 1;
}

// ---------------------------------------------------------------- changing what is there
static int64_t make_folder(const char *path) { // 1, or 0 if it was there already
  const int64_t r = CALL(mkdirat, AT_FDCWD, path, 0777);
  struct stat st;
  if (r >= 0) return 1;
  return stat_at(AT_FDCWD, path, &st, true) >= 0 && S_ISDIR(st.st_mode) ? 0 : r;
}

HUZ_ABI int64_t huz_file_folder(const char *p, int64_t n) { // with those above it. 1, or 0 if it was there already
  static const char WHAT[] = "cannot make the folder";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return -1;
  int64_t r = make_folder(path.s);
  for (int64_t i = 1; r == -ENOENT && i < n; i++) {
    if (path.s[i] != '/') continue;
    path.s[i] = 0;
    const int64_t above = make_folder(path.s);
    path.s[i] = '/';
    if (above < 0) return failed(WHAT, p, n, above);
  }
  if (r == -ENOENT) r = make_folder(path.s);
  return r < 0 ? failed(WHAT, p, n, r) : r;
}

// Deletes a name in an open folder, and if it is a folder everything in it. Links are deleted, not followed. `at` is the
// path for a message; where it has no room for a longer one it stays as it is.
static int64_t remove_tree(int64_t dir, const char *name, Path *at, int64_t n) {
  int64_t r = CALL(unlinkat, (int)dir, name, 0);
  if (r >= 0) return 0;
  const int64_t h = open_folder(dir, name, false);
  if (h < 0) return h == -ENOTDIR || h == -ELOOP || h == -ENOENT ? r : h;
  Grow g = {0};
  r = names_in(h, &g);
  for (int64_t i = 0; r >= 0 && i < g.n; i += (int64_t)strlen(g.p + i) + 1) {
    const char *below = g.p + i + 1;
    const int64_t m = (int64_t)strlen(below), end = n + 1 + m < (int64_t)sizeof at->s ? n + 1 + m : n;
    if (end > n) at->s[n] = '/', memcpy(at->s + n + 1, below, (size_t)m + 1);
    r = remove_tree(h, below, at, end);
    if (r >= 0) at->s[n] = 0;
  }
  grow_drop(&g);
  shut(h);
  return r < 0 ? r : CALL(unlinkat, (int)dir, name, AT_REMOVEDIR);
}

// Deletes a file, a link or an empty folder. all: a folder with everything in it
HUZ_ABI int64_t huz_file_remove(const char *p, int64_t n, int64_t all) {
  static const char WHAT[] = "cannot delete";
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, WHAT)) return -1;
  if (all) {
    if (whole_disk(p, n)) return refused(WHAT, p, n, "this is the whole disk");
    Path at = path;
    const int64_t r = remove_tree(AT_FDCWD, path.s, &at, n);
    return r < 0 ? failed(WHAT, at.s, (int64_t)strlen(at.s), r) : 1;
  }
  int64_t r = CALL(unlinkat, AT_FDCWD, path.s, 0);
  if (r == -EISDIR || r == -EPERM) { // what Linux and macOS say about a folder
    const int64_t folder = CALL(unlinkat, AT_FDCWD, path.s, AT_REMOVEDIR);
    if (folder != -ENOTDIR) r = folder;
  }
  return r < 0 ? failed(WHAT, p, n, r) : 1;
}

HUZ_ABI int64_t huz_file_rename(const char *p, int64_t n, const char *to,
                                int64_t m) { // -2: the new place is on another disk
  static const char WHAT[] = "cannot rename";
  huz_outside = 1;
  Path a, b;
  if (!path_of(&a, p, n, WHAT) || !path_of(&b, to, m, "cannot rename to")) return -1;
#ifdef __linux__
  const int64_t r = CALL(renameat2, AT_FDCWD, a.s, AT_FDCWD, b.s, 0);
#else
  const int64_t r = CALL(rename, a.s, b.s);
#endif
  return r < 0 ? failed(WHAT, p, n, r), r == -EXDEV ? -2 : -1 : 1;
}

static int64_t copy_bytes(int64_t from, int64_t to) {
#ifdef __linux__ // inside the kernel, on some disks without moving a byte; 0 at once: the kernel cannot do it for this file
  int64_t r, sum = 0;
  while ((r = CALL(copy_file_range, from, 0, to, 0, 1 << 30, 0)) > 0) sum += r;
  if (r == 0 && sum) return 0;
  if (r < 0 && sum) return r;
#endif
  const int64_t room = 1 << 18;
  char *b = huz_alloc(room);
  int64_t n;
  while ((n = AGAIN(CALL(read, (int)from, b, (size_t)room))) > 0)
    for (int64_t i = 0; i < n;) {
      const int64_t k = AGAIN(CALL(write, (int)to, b + i, (size_t)(n - i)));
      if (k <= 0) return huz_free(b, room), k ? k : -EIO;
      i += k;
    }
  huz_free(b, room);
  return n;
}

HUZ_ABI int64_t huz_file_copy(const char *p, int64_t n, const char *to,
                              int64_t m) { // what is in it, and its permissions
  static const char WHAT[] = "cannot copy", WHERE[] = "cannot copy to";
  huz_outside = 1;
  Path a, b;
  struct stat st, other;
  if (!path_of(&a, p, n, WHAT) || !path_of(&b, to, m, WHERE)) return -1;
  const int64_t from = open_file(a.s, F_READ);
  int64_t r = from < 0 ? from : CALL(fstat, (int)from, &st);
  if (r >= 0 && S_ISDIR(st.st_mode)) r = -EISDIR;
  if (r < 0) return shut(from), failed(WHAT, p, n, r);
#ifdef __APPLE__ // a file that is not there yet: no byte is copied before one of the two changes
  if (S_ISREG(st.st_mode) && !fclonefileat((int)from, AT_FDCWD, b.s, 0)) {
    utimensat(AT_FDCWD, b.s, NULL, 0);
    return shut(from), 1;
  }
#endif
  const int64_t h = HANDLE_OF(CALL(openat, AT_FDCWD, b.s, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOCTTY, 0600));
  r = h < 0 ? h : CALL(fstat, (int)h, &other);
  if (r >= 0 && st.st_dev == other.st_dev && st.st_ino == other.st_ino)
    return shut(from), shut(h), refused(WHERE, to, m, "it is the same file");
  if (r >= 0 && S_ISREG(other.st_mode)) r = CALL(ftruncate, (int)h, 0);
  if (r >= 0) r = copy_bytes(from, h);
  if (r >= 0 && S_ISREG(other.st_mode)) r = CALL(fchmod, (int)h, st.st_mode & 0777);
  shut(from);
  if (h >= 0) {
    const int64_t end = CALL(close, (int)h); // some disks say only now that they are full
    if (r >= 0) r = end;
  }
  return r < 0 ? failed(WHERE, to, m, r) : 1;
}

HUZ_ABI int64_t huz_file_link(const char *p, int64_t n, const char *at, int64_t m,
                              int64_t hard) { // at becomes a link to p
  static const char WHAT[] = "cannot make the link";
  huz_outside = 1;
  Path a, b;
  if (!path_of(&a, p, n, WHAT) || !path_of(&b, at, m, WHAT)) return -1;
  const int64_t r =
      hard ? CALL(linkat, AT_FDCWD, a.s, AT_FDCWD, b.s, AT_SYMLINK_FOLLOW) : CALL(symlinkat, a.s, AT_FDCWD, b.s);
  return r < 0 ? failed(WHAT, at, m, r) : 1;
}
#endif
