// rt_proc.h - part of rt.c in the larger runtime, for lib/os.huz: the time of day, what surrounds the program, and other
// programs.
//
// A command is a list of texts: the folder to run it in ("" for this one), the program, its arguments. No shell reads it.

enum { // os_number
  N_CORES,
  N_PID,
  N_SYSTEM,    // 1 macOS, 2 Linux, 3 Windows
  N_PROCESSOR, // 1 arm64, 2 x64, 3 riscv64
  N_MEMORY,
  N_COLUMNS, // of the terminal, 0 without one
  N_ROWS,
  N_TERMINAL // and above: is the handle 0, 1, 2 one?
};

enum { S_HERE, S_PIPE, S_NOTHING, S_OUT }; // where a stream of another program goes: 2 bits for each of the three

static int64_t started_pipe[3] = {-1, -1, -1};

static Grow taken[2]; // what the last program of proc_run has written to its output and its error output

#ifdef _WIN32
#include "rt_proc_win.h"
#else
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#ifdef __linux__
#include <sched.h>
#include <sys/sysinfo.h>
#else
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/event.h>
#include <sys/random.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#endif

// ---------------------------------------------------------------- time
HUZ_ABI int64_t huz_os_now(void) {
  huz_outside = 1;
  int64_t t[2] = {0, 0};
#ifdef __linux__
  CALL(clock_gettime, 0, t); // CLOCK_REALTIME
#else
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  t[0] = now.tv_sec, t[1] = now.tv_nsec;
#endif
  return t[0] * 1000000000 + t[1];
}

HUZ_ABI void huz_os_sleep(int64_t ms) {
  huz_outside = 1;
  huz_rt_flush();
  const int64_t deadline = until(ms < 0 ? 0 : ms);
  struct pollfd p = {.fd = stop_pipe[0], .events = POLLIN};
  if (poll_all(&p, stop_pipe[0] >= 0, deadline) > 0) stop_news();
}

// ---------------------------------------------------------------- the environment
#ifdef HUZ_NO_LIBC
// The kernel puts it behind the arguments. The first change copies the list of addresses.
static char **environment;
static int64_t env_room; // in the copy, 0 before there is one

static char **env_all(void) {
  if (!environment) environment = g_argv + g_argc + 1;
  return environment;
}

static char **env_place(const char *name, int64_t n) { // or the end of the list
  char **e = env_all();
  while (*e && (memcmp(*e, name, (size_t)n) || (*e)[n] != '=')) e++;
  return e;
}

static const char *env_get(const char *name) {
  const int64_t n = (int64_t)strlen(name);
  char **e = env_place(name, n);
  return *e ? *e + n + 1 : NULL;
}

// A new value takes memory that stays in use until the program ends
static bool env_change(const char *name, int64_t n, const char *value, int64_t m, bool remove) {
  static char *room;
  static int64_t rest;
  char **e = env_place(name, n);
  if (!*e && remove) return true;
  int64_t count = 0;
  while (environment[count]) count++;
  if (count + 2 > env_room) {
    const int64_t more = count * 2 + 64, at = e - environment;
    char **copy = sys_pages((size_t)more * sizeof *copy);
    if (!copy) return false;
    memcpy(copy, environment, (size_t)count * sizeof *copy);
    if (env_room) sys_unpages(environment, (size_t)env_room * sizeof *copy);
    environment = copy, env_room = more, e = copy + at;
  }
  if (remove) {
    memmove(e, e + 1, (size_t)(environment + count - e) * sizeof *e);
    return true;
  }
  const int64_t size = n + m + 2;
  if (size > rest) {
    const int64_t more = size > 65536 ? size : 65536;
    char *p = sys_pages((size_t)more);
    if (!p) return false;
    room = p, rest = more;
  }
  memcpy(room, name, (size_t)n);
  room[n] = '=';
  memcpy(room + n + 1, value, (size_t)m); // a zero follows: the memory is new
  *e = room;
  room += size, rest -= size;
  return true;
}
#else
extern char **environ;

static char **env_all(void) { return environ; }

static const char *env_get(const char *name) { return getenv(name); }

static bool env_change(const char *name, int64_t n, const char *value, int64_t m, bool remove) {
  (void)n;
  char *text = huz_alloc(m + 1);
  memcpy(text, value, (size_t)m);
  text[m] = 0;
  const int r = remove ? unsetenv(name) : setenv(name, text, 1);
  huz_free(text, m + 1);
  return r == 0;
}
#endif

static bool env_name(Path *to, const char *p, int64_t n) {
  return c_path(to->s, sizeof to->s, p, n) && !memchr(p, '=', (size_t)n);
}

HUZ_ABI HuzPN huz_os_env(const char *p, int64_t n) { // null if it is not set
  huz_outside = 1;
  Path name;
  const char *v = env_name(&name, p, n) ? env_get(name.s) : NULL;
  return v ? text_copy(v, (int64_t)strlen(v)) : (HuzPN){NULL, 0};
}

HUZ_ABI HuzPN huz_os_env_at(int64_t i) { // NAME=value, null behind the last one
  huz_outside = 1;
  char **e = env_all();
  while (*e && i-- > 0) e++;
  return *e ? text_copy(*e, (int64_t)strlen(*e)) : (HuzPN){NULL, 0};
}

HUZ_ABI int64_t huz_os_env_set(const char *p, int64_t n, const char *value, int64_t m, int64_t remove) {
  huz_outside = 1;
  Path name;
  if (!env_name(&name, p, n)) return refused("cannot set", p, n, "this is no name for a variable");
  if (memchr(value, 0, (size_t)m)) return refused("cannot set", p, n, "the value has a zero byte");
  return env_change(name.s, n, value, m, remove) ? 1 : failed("cannot set", p, n, -ENOMEM);
}

// ---------------------------------------------------------------- this program
HUZ_ABI HuzPN huz_os_folder(void) {
  huz_outside = 1;
  Path p;
#ifdef __linux__
  const int64_t r = CALL(getcwd, p.s, sizeof p.s);
#else
  const int64_t r = getcwd(p.s, sizeof p.s) ? 0 : -errno;
#endif
  if (r < 0) return (void)failed("cannot tell the folder", "", 0, r), (HuzPN){NULL, 0};
  return text_copy(p.s, (int64_t)strlen(p.s));
}

HUZ_ABI int64_t huz_os_enter(const char *p, int64_t n) {
  huz_outside = 1;
  Path path;
  if (!path_of(&path, p, n, "cannot go to")) return -1;
  const int64_t r = CALL(chdir, path.s);
  return r < 0 ? failed("cannot go to", p, n, r) : 1;
}

HUZ_ABI HuzPN huz_os_program(void) { // the path of the file that runs
  huz_outside = 1;
  Path p;
#ifdef __linux__
  const int64_t n = CALL(readlinkat, AT_FDCWD, "/proc/self/exe", p.s, sizeof p.s);
  if (n < 0) return (void)failed("cannot tell the program", "", 0, n), (HuzPN){NULL, 0};
  return text_copy(p.s, n);
#else
  uint32_t size = sizeof p.s;
  if (_NSGetExecutablePath(p.s, &size)) return (HuzPN){NULL, 0};
  char *full = realpath(p.s, NULL);
  const HuzPN r = text_copy(full ? full : p.s, (int64_t)strlen(full ? full : p.s));
  free(full);
  return r;
#endif
}

HUZ_ABI HuzPN huz_os_computer(void) { // its name in the network
  huz_outside = 1;
  struct utsname u = {0};
#ifdef __linux__
  CALL(uname, &u);
#else
  uname(&u);
#endif
  return text_copy(u.nodename, (int64_t)strlen(u.nodename));
}

HUZ_ABI int64_t huz_os_random(uint8_t *p, int64_t n) { // fills the list with bytes that nobody can foretell
  huz_outside = 1;
  for (int64_t i = 0; i < n;) {
    const int64_t some = n - i < 256 ? n - i : 256;
#ifdef __linux__
    const int64_t r = AGAIN(CALL(getrandom, p + i, some, 0));
#else
    const int64_t r = getentropy(p + i, (size_t)some) ? -errno : some;
#endif
    if (r <= 0) return failed("cannot make random bytes", "", 0, r);
    i += r;
  }
  return 1;
}

HUZ_ABI void huz_os_flush(void) { huz_rt_flush(); }

static bool is_terminal(int64_t h) {
#ifdef __linux__
  char settings[256];
  return CALL(ioctl, h, 0x5401, settings) >= 0; // TCGETS
#else
  return isatty((int)h);
#endif
}

HUZ_ABI int64_t huz_os_number(int64_t which) {
  huz_outside = 1;
  switch (which) {
  case N_CORES: {
#ifdef __linux__ // those that the program may use
    uint64_t set[128];
    const int64_t r = CALL(sched_getaffinity, 0, sizeof set, set);
    int64_t n = 0;
    for (int64_t i = 0; i < r / 8; i++) n += __builtin_popcountll(set[i]);
#else
    const int64_t n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    return n > 0 ? n : 1;
  }
  case N_PID: return CALL(getpid);
#ifdef __APPLE__
  case N_SYSTEM: return 1;
#else
  case N_SYSTEM: return 2;
#endif
#ifdef __aarch64__
  case N_PROCESSOR: return 1;
#elif defined __x86_64__
  case N_PROCESSOR: return 2;
#else
  case N_PROCESSOR: return 3;
#endif
  case N_MEMORY: {
#ifdef __linux__
    struct sysinfo s = {0};
    CALL(sysinfo, &s);
    return (int64_t)s.totalram * s.mem_unit;
#else
    int64_t bytes = 0;
    size_t size = sizeof bytes;
    sysctlbyname("hw.memsize", &bytes, &size, NULL, 0);
    return bytes;
#endif
  }
  case N_COLUMNS:
  case N_ROWS:
    for (int h = 1; h <= 3; h++) { // the output, the error output, the input
      struct winsize w = {0};
      if (CALL(ioctl, h % 3, TIOCGWINSZ, &w) >= 0 && w.ws_col) return which == N_COLUMNS ? w.ws_col : w.ws_row;
    }
    return 0;
  default: return which >= N_TERMINAL && is_terminal(which - N_TERMINAL);
  }
}

// ---------------------------------------------------------------- starting a program
typedef struct {
  char *const *argv;
  const char *folder; // or NULL
  int64_t stream[3];  // what becomes its input, output and error output; less than 0: as in this program
} Start;

static int64_t above_2(int64_t h) { // a pipe must not stand where a stream of the new program will be
  if (h < 0 || h > 2) return h;
#ifdef __linux__
  const int64_t up = CALL(fcntl, h, F_DUPFD_CLOEXEC, 3);
#else
  const int64_t up = CALL(fcntl, (int)h, F_DUPFD_CLOEXEC, 3);
#endif
  shut(h);
  return up;
}

#ifdef __linux__
typedef struct {
  const Start *s;
  char **env;
  uint64_t signals;
  int64_t report; // a pipe that gets the reason if it does not work. Programs that start close it
} Child;

// Runs in the new process, which still shares all memory with this program. This program waits meanwhile. (Not where
// something else plays the processor, as on a Mac that runs programs for Intel's: there the memory is a copy.)
__attribute__((used)) static _Noreturn void child(Child *c) {
  const Start *s = c->s;
  if (stop_pipe[0] >= 0) call_on(SIGINT, SIG_DFL), call_on(SIGTERM, SIG_DFL);
  int64_t r = 0;
  for (int i = 0; i < 3 && r >= 0; i++)
    if (s->stream[i] >= 0) r = CALL(dup3, s->stream[i], i, 0);
  if (r >= 0 && s->folder) r = CALL(chdir, s->folder);
  if (r >= 0) {
    const char *name = s->argv[0], *path = NULL;
    const size_t n = strlen(name);
    if (!memchr(name, '/', n)) {
      static const char PATH[] = "PATH=";
      for (char **e = c->env; *e && !path; e++)
        if (!memcmp(*e, PATH, sizeof PATH - 1)) path = *e + sizeof PATH - 1;
      if (!path) path = "/usr/local/bin:/usr/bin:/bin";
    }
    CALL(rt_sigprocmask, 2, &c->signals, NULL, 8); // SIG_SETMASK
    if (!path) {
      r = CALL(execve, name, s->argv, c->env);
    } else {
      bool forbidden = false;
      r = -ENOENT;
      for (const char *at = path;; at++) {
        const char *end = at;
        while (*end && *end != ':') end++;
        const size_t len = (size_t)(end - at);
        char full[4096];
        if (len + n + 2 <= sizeof full) {
          memcpy(full, at, len);
          full[len] = '/';
          memcpy(full + len + (len > 0), name, n + 1); // an empty part is the folder itself
          r = CALL(execve, full, s->argv, c->env);
          if (r == -EACCES) forbidden = true;
          if (r != -ENOENT && r != -ENOTDIR && r != -EACCES) break;
        }
        at = end;
        if (!*at) break;
      }
      if (forbidden && r == -ENOENT) r = -EACCES;
    }
  }
  CALL(write, c->report, &r, sizeof r);
  for (;;) CALL(exit_group, 127);
}

static int64_t spawn(const Start *s) {
  char stack[32768] __attribute__((aligned(16)));
  Child c = {.s = s, .env = env_all()};
  int report[2];
  if (!make_pipe(report)) return -EMFILE;
  c.report = above_2(report[1]);
  uint64_t all = ~0ull;
  CALL(rt_sigprocmask, 0, &all, &c.signals, 8); // SIG_BLOCK: no handler may run while two programs share the memory
  const int64_t flags =
      0x100 | 0x4000 | SIGCHLD; // CLONE_VM, CLONE_VFORK: wait until it runs something else or has ended
#ifdef __aarch64__
  register int64_t r __asm__("x0") = flags, top __asm__("x1") = (int64_t)(stack + sizeof stack);
  register int64_t x2 __asm__("x2") = 0, x3 __asm__("x3") = 0, x4 __asm__("x4") = 0, nr __asm__("x8") = __NR_clone;
  register void *arg __asm__("x9") = &c;
  __asm__ volatile("svc 0\n  cbnz x0, 1f\n  mov x29, #0\n  mov x30, #0\n  mov x0, x9\n  b child\n1:"
                   : "+r"(r)
                   : "r"(top), "r"(x2), "r"(x3), "r"(x4), "r"(nr), "r"(arg)
                   : "memory", "cc");
#else
  int64_t r = __NR_clone;
  register int64_t r10 __asm__("r10") = 0, r8 __asm__("r8") = 0;
  register void *arg __asm__("r9") = &c;
  __asm__ volatile("syscall\n  test %%rax, %%rax\n  jnz 1f\n  xor %%ebp, %%ebp\n  mov %%r9, %%rdi\n  call child\n1:"
                   : "+a"(r)
                   : "D"(flags), "S"(stack + sizeof stack), "d"(0), "r"(r10), "r"(r8), "r"(arg)
                   : "rcx", "r11", "memory", "cc");
#endif
  CALL(rt_sigprocmask, 2, &c.signals, NULL, 8);
  shut(c.report);
  int64_t why = 0;
  if (r >= 0 && AGAIN(CALL(read, report[0], &why, sizeof why)) > 0) {
    AGAIN(CALL(wait4, r, 0, 0, 0));
    r = why;
  }
  shut(report[0]);
  return r;
}
#else
static int64_t spawn(const Start *s) {
  posix_spawn_file_actions_t files;
  posix_spawnattr_t how;
  posix_spawn_file_actions_init(&files);
  posix_spawnattr_init(&how);
  for (int i = 0; i < 3; i++) posix_spawn_file_actions_adddup2(&files, s->stream[i] >= 0 ? (int)s->stream[i] : i, i);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations" // its new name is only in macOS 26
  if (s->folder) posix_spawn_file_actions_addchdir_np(&files, s->folder);
#pragma clang diagnostic pop
  sigset_t none, all;
  sigemptyset(&none), sigfillset(&all);
  posix_spawnattr_setsigmask(&how, &none);
  posix_spawnattr_setsigdefault(&how, &all);
  posix_spawnattr_setflags(&how, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
  pid_t pid;
  const int r = posix_spawnp(&pid, s->argv[0], &files, &how, s->argv, environ);
  posix_spawnattr_destroy(&how);
  posix_spawn_file_actions_destroy(&files);
  return r ? -r : pid;
}
#endif

HUZ_ABI int64_t huz_proc_start(const Str *words, int64_t count, int64_t how) {
  static const char WHAT[] = "cannot start";
  huz_outside = 1;
  for (int i = 0; i < 3; i++) started_pipe[i] = -1;
  if (count < 2 || !words[1].n) return refused(WHAT, "", 0, "the command is empty");
  const char *name = words[1].p;
  const int64_t nname = words[1].n;
  int64_t size = (count + 1) * (int64_t)sizeof(char *);
  for (int64_t i = 0; i < count; i++) {
    if (words[i].n && memchr(words[i].p, 0, (size_t)words[i].n))
      return refused(WHAT, name, nname, "an argument has a zero byte");
    size += words[i].n + 1;
  }
  char **argv = huz_alloc(size), *to = (char *)(argv + count + 1);
  for (int64_t i = 0; i < count; i++) {
    argv[i] = to;
    if (words[i].n) memcpy(to, words[i].p, (size_t)words[i].n);
    to += words[i].n;
    *to++ = 0;
  }
  argv[count] = NULL;
  struct stat st;
#ifdef __linux__
  int64_t r = words[0].n ? CALL(newfstatat, AT_FDCWD, argv[0], &st, 0) : 0;
#else
  int64_t r = words[0].n ? CALL(stat, argv[0], &st) : 0;
#endif
  if (r >= 0 && words[0].n && !S_ISDIR(st.st_mode)) r = -ENOTDIR;
  if (r < 0) return huz_free(argv, size), failed("cannot run a program in", words[0].p, words[0].n, r);
  Start s = {.argv = argv + 1, .folder = words[0].n ? argv[0] : NULL, .stream = {-1, -1, -1}};
  int64_t nothing = -1;
  for (int i = 0; i < 3 && r >= 0; i++) {
    const int64_t where = how >> 2 * i & 3;
    int h[2];
    if (where == S_PIPE) {
      if (!make_pipe(h)) {
        r = -EMFILE;
        break;
      }
      s.stream[i] = above_2(h[i > 0]), started_pipe[i] = above_2(h[i == 0]);
    } else if (where == S_NOTHING) {
      if (nothing < 0) nothing = above_2(HANDLE_OF(CALL(openat, AT_FDCWD, "/dev/null", O_RDWR | O_CLOEXEC)));
      s.stream[i] = r = nothing;
    } else if (where == S_OUT) {
      s.stream[i] = s.stream[1] >= 0 ? s.stream[1] : 1;
    }
  }
  huz_rt_flush();
  if (r >= 0) r = spawn(&s);
  for (int i = 0; i < 3; i++)
    if (s.stream[i] > 2 && s.stream[i] != nothing && (how >> 2 * i & 3) == S_PIPE) shut(s.stream[i]);
  shut(nothing);
  if (r < 0)
    for (int i = 0; i < 3; i++) shut(started_pipe[i]), started_pipe[i] = -1;
  huz_free(argv, size);
  return r < 0 ? failed(WHAT, name, nname, r) : r;
}

// ---------------------------------------------------------------- its end
static int64_t exit_code(int status) { return status & 127 ? 128 + (status & 127) : status >> 8 & 255; }

// A handle that can be read as soon as the process has ended, or less than 0
static int64_t watch(int64_t pid) {
#ifdef __linux__
  return HANDLE_OF(kernel(434, pid, 0, 0, 0, 0, 0)); // pidfd_open, since Linux 5.3
#else
  const int64_t h = HANDLE_OF(CALL(kqueue));
  if (h < 0) return h;
  fcntl((int)h, F_SETFD, FD_CLOEXEC);
  struct kevent e;
  EV_SET(&e, (uintptr_t)pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, NULL);
  if (!kevent((int)h, &e, 1, NULL, 0, NULL)) return h;
  shut(h);
  return -1;
#endif
}

static bool has_ended(int64_t pid, int64_t *code) { // less than 0: it is none of ours
  int status = 0;
#ifdef __linux__
  const int64_t r = CALL(wait4, pid, &status, WNOHANG, 0);
#else
  const int64_t r = CALL(waitpid, (pid_t)pid, &status, WNOHANG);
#endif
  *code = r < 0 ? r : exit_code(status);
  return r != 0;
}

// Waits a little longer each time, for where watch does not work: a kernel before 5.3. False: the time is up, or a signal came
static bool nap(int64_t *ns, int64_t deadline) {
  const int64_t now = sys_clock(), then = now + *ns < deadline ? now + *ns : deadline;
  struct pollfd p = {.fd = stop_pipe[0], .events = POLLIN};
  if (now >= deadline || (poll_all(&p, stop_pipe[0] >= 0, then) > 0 && stop_news())) return false;
  if (*ns < 5000000) *ns *= 2;
  return true;
}

HUZ_ABI int64_t huz_proc_wait(int64_t pid, int64_t ms) { // its exit code, or -2 if it still runs
  huz_outside = 1;
  huz_rt_flush();
  const int64_t deadline = until(ms);
  int64_t code, ns = 100000;
  bool ended = has_ended(pid, &code);
  if (!ended && ms) {
    const int64_t h = watch(pid);
    bool more = true;
    while (more && !(ended = has_ended(pid, &code)))
      more = h >= 0 ? wait_for(h, false, deadline) > 0 : nap(&ns, deadline);
    if (!ended) ended = has_ended(pid, &code);
    shut(h);
  }
  return !ended ? -2 : code < 0 ? failed("cannot wait for a program", "", 0, code) : code;
}

HUZ_ABI int64_t huz_proc_kill(int64_t pid, int64_t now) { // now: it cannot say no
  huz_outside = 1;
  const int64_t r = CALL(kill, (pid_t)pid, now ? SIGKILL : SIGTERM);
  return r < 0 ? failed("cannot end a program", "", 0, r) : 1;
}

HUZ_ABI int64_t huz_proc_pipe(int64_t which) { // this program's end of a pipe of the last proc_start, or -1
  const int64_t h = started_pipe[which];
  started_pipe[which] = -1;
  return h;
}

// Writing to a program that has ended is an error like others, and not the end of this one (SIGPIPE)
static int64_t pipe_write(int64_t h, const char *p, int64_t n) {
#ifdef __linux__
  const uint64_t signal = 1ull << (SIGPIPE - 1);
  uint64_t was = 0;
  const int64_t none[2] = {0, 0};
  CALL(rt_sigprocmask, 0, &signal, &was, 8); // SIG_BLOCK
  const int64_t r = AGAIN(CALL(write, h, p, n));
  if (r == -EPIPE && !(was & signal)) CALL(rt_sigtimedwait, &signal, NULL, none, 8); // take it away
  CALL(rt_sigprocmask, 2, &was, NULL, 8);
  return r;
#else
  fcntl((int)h, F_SETNOSIGPIPE, 1);
  return AGAIN(CALL(write, (int)h, p, (size_t)n));
#endif
}

// ---------------------------------------------------------------- running a program to its end
static bool take(int64_t h, Grow *to) { // all that is there. False: there will be no more
  for (;;) {
    char *room = grow_room(to, 65536);
    const int64_t r = AGAIN(CALL(read, (int)h, room, 65536));
    if (r <= 0) return r == -EAGAIN;
    to->n += r;
  }
}

// Gives its exit code, or -2 if the time was up: then it was ended. Its output and error output, if `how` puts them into
// pipes, are in `taken` afterwards. Programs that it has started itself and that still hold the pipes are not waited for.
HUZ_ABI int64_t huz_proc_run(const Str *words, int64_t count, const char *in, int64_t nin, int64_t ms, int64_t how) {
  huz_outside = 1;
  grow_drop(&taken[0]), grow_drop(&taken[1]);
  const int64_t pid = huz_proc_start(words, count, how);
  if (pid < 0) return -1;
  const int64_t deadline = until(ms);
  int64_t h[4], code, ns = 100000;
  bool ended = false, late = false;
  for (int i = 0; i < 3; i++) {
    h[i] = huz_proc_pipe(i);
    if (h[i] >= 0) CALL(fcntl, (int)h[i], F_SETFL, O_NONBLOCK);
  }
  h[3] = watch(pid);
  if (nin <= 0) shut(h[0]), h[0] = -1;
  while (!ended) {
    struct pollfd p[4];
    for (int i = 0; i < 4; i++) p[i] = (struct pollfd){.fd = (int)h[i], .events = i ? POLLIN : POLLOUT};
    int64_t then = deadline;
    if (h[3] < 0) { // see nap
      then = sys_clock() + ns < deadline ? sys_clock() + ns : deadline;
      if (ns < 5000000) ns *= 2;
    }
    const int64_t r = poll_all(p, 4, then);
    if (r > 0 && p[0].revents) {
      const int64_t k = pipe_write(h[0], in, nin);
      if (k > 0) in += k, nin -= k;
      if (!nin || (k < 0 && k != -EAGAIN)) shut(h[0]), h[0] = -1;
    }
    for (int i = 1; i < 3; i++)
      if (r > 0 && p[i].revents && !take(h[i], &taken[i - 1])) shut(h[i]), h[i] = -1;
    if (r <= 0 && sys_clock() >= deadline) {
      CALL(kill, (pid_t)pid, SIGKILL);
      late = true;
#ifdef __linux__
      AGAIN(CALL(wait4, pid, 0, 0, 0));
#else
      AGAIN(CALL(waitpid, (pid_t)pid, NULL, 0));
#endif
      break;
    }
    if (h[3] < 0 || p[3].revents) ended = has_ended(pid, &code);
  }
  for (int i = 1; i < 3; i++)
    if (h[i] >= 0) take(h[i], &taken[i - 1]);
  for (int i = 0; i < 4; i++) shut(h[i]);
  return late ? -2 : code < 0 ? failed("cannot wait for a program", "", 0, code) : code;
}

HUZ_ABI HuzPN huz_proc_taken(int64_t which) { return grow_end(&taken[which]); }
#endif
