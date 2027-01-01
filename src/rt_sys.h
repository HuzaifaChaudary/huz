// rt_sys.h - part of rt.c in the larger runtime (HUZ_MORE): what rt_proc.h, rt_files.h and rt_net.h have in common.
//
//   failed, refused   keep the reason for sys_problem, and give -1
//   Grow              a text that becomes longer and longer, until it is given to the program
//   until, left       a time limit in milliseconds as a moment of sys_clock, and how much of it is left
//   Path, path_of     a path as the system wants it
//   wait_for          waits for a handle, or until the time is up or somebody has pressed Ctrl-C
//   CALL              a call of the system: 0 or more, or less than 0 for an error, which is -errno. Linux: always the
//                     kernel, also inside the compiler, so that `huz run` and a finished program do the same. Not on Windows
//
// Errors are the numbers of errno.h on all systems, less than 0. rt_sys_win.h translates those of Windows.
//
// Every function for programs gives 0 or more if it worked and less than 0 if not, or a null pointer. They change
// nothing of the memory lists of compiled code but through huz_alloc and huz_free. Each starts with HUZ_ABI: without it
// everything works but on Windows, where programs would pass the arguments in the wrong registers.

#include <errno.h>

enum { OTHER_CODES = 100000 }; // numbers of Windows that errno has no name for, added to this

#define PER_THREAD // what each thread has for itself, as soon as there are threads

// ---------------------------------------------------------------- why something failed
static PER_THREAD struct {
  const char *what; // "cannot open", NULL if nothing has failed
  const char *why;  // or NULL: code says it
  int64_t code;     // of the system
  int64_t n;
  char name[500];
} trouble;

static int64_t refused(const char *what, const char *name, int64_t n, const char *why) {
  const int64_t most = sizeof trouble.name;
  trouble.what = what, trouble.why = why;
  trouble.n = n < most ? n : most;
  if (trouble.n > 0) memmove(trouble.name, name + n - trouble.n, (size_t)trouble.n); // the end says more than the start
  return -1;
}

static int64_t failed(const char *what, const char *name, int64_t n, int64_t code) { // code: as CALL gives it
  trouble.code = code;
  return refused(what, name, n, NULL);
}

static const char *reason(int64_t code) {
  switch (-code) {
  case ENOENT: return "there is no such file or folder";
  case EACCES:
  case EPERM: return "this is not allowed";
  case EEXIST: return "it is there already";
  case ENOTDIR: return "a part of the path is not a folder";
  case EISDIR: return "it is a folder";
  case ENOTEMPTY: return "the folder is not empty";
  case ENOSPC: return "the disk is full";
#ifdef EDQUOT
  case EDQUOT: return "your share of the disk is used up";
#endif
  case EROFS: return "the disk can only be read";
  case EFBIG: return "the file is too large";
  case EMFILE:
  case ENFILE: return "too many files and connections are open";
  case ENAMETOOLONG: return "the name is too long";
  case ELOOP: return "a link leads back to itself";
  case EXDEV: return "it is on another disk";
  case EBUSY:
  case ETXTBSY: return "it is in use";
  case EIO: return "the device does not work";
  case ENXIO:
  case ENODEV: return "there is no such device";
  case EINVAL: return "the system does not accept this";
  case EOPNOTSUPP:
#if ENOTSUP != EOPNOTSUPP
  case ENOTSUP:
#endif
  case ENOSYS: return "the system cannot do this";
  case ENOMEM:
  case ENOBUFS: return "there is not enough memory";
  case EBADF: return "it is closed";
  case EAGAIN: return "nothing is there yet";
  case EINTR: return "a signal came";
  case ENOEXEC: return "this is not a program for this computer";
  case ESRCH:
  case ECHILD: return "there is no such program";
  case EPIPE: return "the other side has closed";
  case ECONNRESET:
  case ECONNABORTED: return "the other side has broken the connection";
  case ECONNREFUSED: return "nobody is listening there";
  case ETIMEDOUT: return "no answer came in time";
  case EADDRINUSE: return "another program uses this address";
  case EADDRNOTAVAIL: return "this computer does not have that address";
  case EAFNOSUPPORT: return "the system does not know this kind of address";
  case ENETDOWN:
  case ENETUNREACH:
#ifdef EHOSTDOWN
  case EHOSTDOWN:
#endif
  case EHOSTUNREACH: return "there is no way to that computer";
  case ENOTCONN: return "there is no connection";
  case EMSGSIZE: return "the message is too long";
  case E2BIG: return "the arguments are too long";
  default: return NULL;
  }
}

// ---------------------------------------------------------------- texts
typedef struct {
  char *p;
  int64_t n, cap;
} Grow;

static char *grow_room(Grow *g, int64_t more) { // at the end; the caller adds to n
  if (g->cap - g->n < more) {
    const HuzPN r = huz_reserve(g->p, g->cap, g->n, more, 1);
    g->p = r.p, g->cap = r.n;
  }
  return g->p + g->n;
}

static void grow_add(Grow *g, const char *p, int64_t n) {
  memcpy(grow_room(g, n), p, (size_t)n);
  g->n += n;
}

static void grow_text(Grow *g, const char *s) { grow_add(g, s, (int64_t)strlen(s)); }

static void grow_drop(Grow *g) {
  if (g->cap) huz_free(g->p, g->cap);
  *g = (Grow){0};
}

static HuzPN text_copy(const char *p, int64_t n) { // programs take the length for the size of the block
  char *t = huz_alloc(n);
  memcpy(t, p, (size_t)n);
  return (HuzPN){t, n};
}

static HuzPN grow_end(Grow *g) {
  const HuzPN r = text_copy(g->p ? g->p : "", g->n);
  grow_drop(g);
  return r;
}

// "cannot open notes.txt: there is no such file or folder", or "" if nothing has failed so far
HUZ_ABI HuzPN huz_sys_problem(void) {
  Grow g = {0};
  if (!trouble.what) return text_copy("", 0);
  grow_text(&g, trouble.what);
  if (trouble.n > 0) {
    grow_text(&g, " ");
    grow_add(&g, trouble.name, trouble.n);
  }
  grow_text(&g, ": ");
  const char *why = trouble.why ? trouble.why : reason(trouble.code);
  if (why) {
    grow_text(&g, why);
  } else {
    char number[24];
    grow_text(&g, "error ");
    grow_add(&g, number, huz_fmt_int(number, -trouble.code % OTHER_CODES));
    grow_text(&g, " of the system");
  }
  return grow_end(&g);
}

// ---------------------------------------------------------------- time
static int64_t until(int64_t ms) { // less than 0: no limit
  const int64_t now = sys_clock();
  return ms < 0 || ms > (INT64_MAX - now) / 1000000 ? INT64_MAX : now + ms * 1000000;
}

#ifndef __linux__
static int64_t left(int64_t deadline) { // milliseconds, rounded up; -1 without a limit
  if (deadline == INT64_MAX) return -1;
  const int64_t ns = deadline - sys_clock();
  return ns <= 0 ? 0 : ns > 1000000000000000 ? 1000000000 : (ns + 999999) / 1000000;
}
#endif

#ifdef _WIN32
#include "rt_sys_win.h"
#else
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>

#ifdef __linux__
#ifndef HUZ_NO_LIBC
#include "rt_kernel.h"
#endif
#define CALL6(nr, a, b, c, d, e, f, ...) \
  kernel(nr, (int64_t)(a), (int64_t)(b), (int64_t)(c), (int64_t)(d), (int64_t)(e), (int64_t)(f))
#define CALL(name, ...) CALL6(__NR_##name, ##__VA_ARGS__, 0, 0, 0, 0, 0, 0)
#else
static int64_t or_error(int64_t r) { return r < 0 ? -errno : r; }

#define CALL(name, ...) or_error(name(__VA_ARGS__))
#endif
#define AGAIN(call) /* and again, as long as a signal comes first */ \
  ({                                                                 \
    int64_t again_;                                                  \
    while ((again_ = (call)) == -EINTR) {                            \
    }                                                                \
    again_;                                                          \
  })

// ---------------------------------------------------------------- paths
typedef struct {
  char s[4096];
} Path;

static bool path_of(Path *to, const char *p, int64_t n, const char *what) { // false after it has called failed
  if (c_path(to->s, sizeof to->s, p, n)) return true;
  if (n >= (int64_t)sizeof to->s) return failed(what, p, n, -ENAMETOOLONG) == 0;
  return refused(what, p, n, n ? "a name cannot contain a zero byte" : "the name is empty") == 0;
}

// ---------------------------------------------------------------- handles
// A program may open 256 files on a Mac and 1024 on Linux, but may also ask for more. That is done when it runs out.
static bool more_handles(void) {
  struct rlimit l;
#ifdef __linux__
  if (CALL(prlimit64, 0, RLIMIT_NOFILE, 0, &l) < 0 || l.rlim_cur >= l.rlim_max) return false;
  l.rlim_cur = l.rlim_max;
  return CALL(prlimit64, 0, RLIMIT_NOFILE, &l, 0) >= 0;
#else
  if (getrlimit(RLIMIT_NOFILE, &l)) return false;
  const rlim_t was = l.rlim_cur;
  for (rlim_t most = l.rlim_max < 1 << 20 ? l.rlim_max : 1 << 20; most > was;
       most /= 2) { // the kernel has its own limit
    l.rlim_cur = most;
    if (!setrlimit(RLIMIT_NOFILE, &l)) return true;
  }
  return false;
#endif
}

#define HANDLE_OF(call) /* of a call that opens something */ \
  ({                                                         \
    int64_t new_ = AGAIN(call);                              \
    if (new_ == -EMFILE && more_handles()) new_ = call;      \
    new_;                                                    \
  })

static void shut(int64_t h) {
  if (h >= 0) CALL(close, (int)h);
}

static bool make_pipe(int *h) { // h[0] to read from, h[1] to write to. Other programs do not get them
#ifdef __linux__
  return HANDLE_OF(CALL(pipe2, h, O_CLOEXEC)) >= 0;
#else
  if (HANDLE_OF(CALL(pipe, h)) < 0) return false;
  fcntl(h[0], F_SETFD, FD_CLOEXEC), fcntl(h[1], F_SETFD, FD_CLOEXEC);
  return true;
#endif
}

// ---------------------------------------------------------------- Ctrl-C
// The first question whether the program shall stop (os_stopped) asks the system to tell it instead of ending it. From
// then on every wait also waits for a byte in a pipe, which the handler writes. Each signal ends one wait, so that the
// program can still finish what it has begun. The second Ctrl-C ends the program as always.
static volatile int stop_came;
static int stop_pipe[2] = {-1, -1};

static void on_stop(int sig) {
  (void)sig;
#ifdef __APPLE__
  const int was = errno;
#endif
  stop_came = 1;
  (void)CALL(write, stop_pipe[1], "", 1);
#ifdef __APPLE__
  errno = was;
#endif
}

static bool stop_news(void) { // has a signal come that no wait has ended for yet?
  char c[16];
  return stop_pipe[0] >= 0 && CALL(read, stop_pipe[0], c, sizeof c) > 0;
}

#if defined __linux__ && defined __x86_64__ // where a handler returns to
extern const char after_signal[] __asm__("huz_after_signal");
__asm__(".text\n.hidden huz_after_signal\n.globl huz_after_signal\nhuz_after_signal:\n  mov $15, %eax\n  syscall\n");
#endif

static void call_on(int sig, void (*handler)(int)) {
#ifdef __linux__
  struct {
    void (*handler)(int);
    uint64_t flags;
    const void *restorer;
    uint64_t mask;
  } sa = {.handler = handler, .flags = 0x80000000}, old = {0}; // SA_RESETHAND: the next one ends the program
#ifdef __x86_64__
  sa.flags |= 0x04000000, sa.restorer = after_signal; // SA_RESTORER
#endif
  CALL(rt_sigaction, sig, 0, &old, 8);
  if (old.handler != SIG_IGN) CALL(rt_sigaction, sig, &sa, 0, 8); // somebody wanted it to be ignored: nohup, a shell
#else
  struct sigaction sa = {.sa_handler = handler, .sa_flags = SA_RESETHAND}, old;
  sigaction(sig, NULL, &old);
  if (old.sa_handler != SIG_IGN) sigaction(sig, &sa, NULL);
#endif
}

HUZ_ABI int64_t huz_os_stopped(void) {
  huz_outside = 1;
  if (stop_pipe[0] < 0) {
    if (!make_pipe(stop_pipe)) return 0;
    for (int i = 0; i < 2; i++) CALL(fcntl, stop_pipe[i], F_SETFL, O_NONBLOCK);
    call_on(SIGINT, on_stop);
    call_on(SIGTERM, on_stop);
  }
  if (stop_came) stop_news(); // it has been told
  return stop_came;
}

// ---------------------------------------------------------------- waiting
static int64_t poll_all(struct pollfd *p, int n, int64_t deadline) {
  for (;;) {
#ifdef __linux__
    int64_t t[2] = {0, 0}, ns = deadline == INT64_MAX ? 0 : deadline - sys_clock();
    if (ns > 0) t[0] = ns / 1000000000, t[1] = ns % 1000000000;
    const int64_t r = CALL(ppoll, p, n, deadline == INT64_MAX ? NULL : t, 0, 8);
#else
    const int64_t ms = left(deadline), r = CALL(poll, p, (nfds_t)n, (int)ms);
#endif
    if (r != -EINTR) return r;
    if (deadline != INT64_MAX && sys_clock() >= deadline) return 0;
  }
}

// 1: something can be read from it (written to it), or it is closed or broken, which reading will tell. 0: the time is up,
// or a signal came; only who waits to read is woken by one. Less than 0: an error.
static int64_t wait_for(int64_t h, bool write, int64_t deadline) {
  struct pollfd p[2] = {{.fd = (int)h, .events = write ? POLLOUT : POLLIN}, {.fd = stop_pipe[0], .events = POLLIN}};
  huz_rt_flush(); // what the program has said so far is seen while it waits
  const int64_t r = poll_all(p, write || stop_pipe[0] < 0 ? 1 : 2, deadline);
  if (r < 0) return r;
  if (p[0].revents) return 1;
  if (r > 0) stop_news();
  return 0;
}
#endif
