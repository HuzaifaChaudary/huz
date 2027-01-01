// os_unix.h - part of os.c: files and processes on macOS and Linux
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>

extern char **environ;

static void start(void) {}

void os_code_free(void *p, size_t n) { munmap(p, n); }

bool os_read_at(int fd, void *p, size_t n, uint64_t at) { return pread(fd, p, n, (off_t)at) == (ssize_t)n; }

bool os_write_at(int fd, const void *p, size_t n, uint64_t at) { return pwrite(fd, p, n, (off_t)at) == (ssize_t)n; }

bool os_replace(const char *from, const char *to) { return rename(from, to) == 0; }

void os_touch(int fd) { futimens(fd, NULL); }

void os_lock(int fd) { flock(fd, LOCK_EX); }

uint32_t os_user(void) { return getuid(); }

const char *os_file_name(const char *path) {
  const char *s = strrchr(path, '/');
  return s ? s + 1 : path;
}

char *os_full_path(const char *path) { return realpath(path, NULL); }

bool os_is_program(const char *path) { return access(path, X_OK) == 0; }

void os_file_state(const char *path, uint64_t state[3]) {
  struct stat st;
  memset(state, 0, 3 * sizeof *state);
  if (stat(path, &st)) return;
#ifdef __APPLE__
  const struct timespec t = st.st_mtimespec;
#else
  const struct timespec t = st.st_mtim;
#endif
  state[0] = (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec;
  state[1] = (uint64_t)st.st_size;
  state[2] = (uint64_t)st.st_ino;
}

bool os_make_executable(int fd) {
  mode_t mask = umask(0);
  umask(mask);
  return fchmod(fd, 0777 & ~mask) == 0;
}

static bool only_mine(const struct stat *st) { return st->st_uid == getuid() && !(st->st_mode & 022); }

bool os_is_mine(int fd) {
  struct stat st;
  return fstat(fd, &st) == 0 && only_mine(&st);
}

const char *os_temp_folder(void) {
  const char *s = getenv("TMPDIR");
  return s ? s : "/tmp";
}

static bool cache_place(char *path, size_t cap) {
  const char *dir = getenv("HUZ_CACHE"), *home = getenv("HOME");
  int n = dir ? snprintf(path, cap, "%s", dir) : 0;
#ifdef __APPLE__
  if (!dir && home && *home) n = snprintf(path, cap, "%s/Library/Caches/huz", home);
#else
  const char *xdg = getenv("XDG_CACHE_HOME");
  if (!dir && xdg && *xdg == '/')
    n = snprintf(path, cap, "%s/huz", xdg);
  else if (!dir && home && *home)
    n = snprintf(path, cap, "%s/.cache/huz", home);
#endif
  return n > 0 && (size_t)n < cap;
}

static bool private_folder(char *path) {
  struct stat st;
  bool more = stat(path, &st) != 0;
  for (char *s = path + 1; more; s++) { // create it, with the folders around it
    char was = *s;
    if (was && was != '/') continue;
    *s = 0, mkdir(path, 0700), *s = was;
    more = was != 0;
  }
  return stat(path, &st) == 0 && S_ISDIR(st.st_mode) && only_mine(&st);
}

void os_each_file(const char *folder, void (*f)(void *to, const char *name, uint64_t size, int64_t used), void *to) {
  DIR *d = opendir(folder);
  if (!d) return;
  for (struct dirent *e; (e = readdir(d));) {
    struct stat st;
    if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode))
      f(to, e->d_name, (uint64_t)st.st_size, (int64_t)st.st_mtime);
  }
  closedir(d);
}

// ---------------------------------------------------------------- processes
typedef struct {
  pid_t pid;
  int in, out, err; // our ends of its three standard streams
} Proc;

static bool proc_start(Proc *p, char *const argv[]) {
  int fd[6] = {-1, -1, -1, -1, -1, -1};
  // Other threads start processes too: a child must not inherit their pipes, or nobody sees the end.
#ifdef __APPLE__
  bool ok = pipe(fd) == 0 && pipe(fd + 2) == 0 && pipe(fd + 4) == 0;
#else
  bool ok = pipe2(fd, O_CLOEXEC) == 0 && pipe2(fd + 2, O_CLOEXEC) == 0 && pipe2(fd + 4, O_CLOEXEC) == 0;
#endif
  if (ok) {
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
#ifdef __APPLE__
    posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);
#endif
    posix_spawn_file_actions_adddup2(&fa, fd[0], 0);
    posix_spawn_file_actions_adddup2(&fa, fd[3], 1);
    posix_spawn_file_actions_adddup2(&fa, fd[5], 2);
    ok = posix_spawn(&p->pid, argv[0], &fa, &at, argv, environ) == 0;
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
  }
  static const uint8_t THEIRS[3] = {0, 3, 5}, OURS[3] = {1, 2, 4};
  for (int i = 0; i < 3; i++) {
    if (fd[THEIRS[i]] >= 0) close(fd[THEIRS[i]]);
    if (!ok && fd[OURS[i]] >= 0) close(fd[OURS[i]]);
  }
  p->in = fd[1], p->out = fd[2], p->err = fd[4];
  return ok;
}

bool os_run(char *const argv[], const void *in, size_t nin, Bytes *out, Bytes *err) {
  Proc p;
  if (!proc_start(&p, argv)) return false;
  // It may stop reading early, for example at an error.
#ifdef __APPLE__
  fcntl(p.in, F_SETNOSIGPIPE, 1);
#else
  signal(SIGPIPE, SIG_IGN);
#endif
  fcntl(p.in, F_SETFL, O_NONBLOCK);
  size_t done = 0;
  if (!nin) close(p.in), p.in = -1;
  while (p.in >= 0 || p.out >= 0 || p.err >= 0) {
    struct pollfd f[3] = {{p.in, POLLOUT, 0}, {p.out, POLLIN, 0}, {p.err, POLLIN, 0}};
    if (poll(f, 3, -1) < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (p.in >= 0 && f[0].revents) {
      ssize_t k = write(p.in, (const char *)in + done, nin - done);
      if (k > 0) done += (size_t)k;
      if (done == nin || (k < 0 && errno != EAGAIN && errno != EINTR)) close(p.in), p.in = -1;
    }
    for (int i = 1; i < 3; i++) {
      int *fd = i == 1 ? &p.out : &p.err;
      Bytes *b = i == 1 ? out : err;
      if (*fd < 0 || !f[i].revents) continue;
      make_room(b);
      ssize_t k = read(*fd, b->p + b->n, b->cap - b->n);
      if (k > 0)
        b->n += (size_t)k;
      else if (k == 0 || errno != EINTR)
        close(*fd), *fd = -1;
    }
  }
  int status;
  while (waitpid(p.pid, &status, 0) < 0)
    if (errno != EINTR) return false;
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
