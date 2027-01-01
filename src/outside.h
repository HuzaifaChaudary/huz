// outside.h - part of main.c, for Linux: `huz run` and `huz test` for programs that call functions of other libraries.
//
// Those functions need the C library of the system, and the compiler has none: it is one file that runs on every Linux.
// So such a program does not run inside the compiler, but as what `huz build` would make of it. The file has no name and
// is gone with the program.
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>

static NORETURN void run_outside(const NativeImage *im, char **args) {
  char err[2048];
  const int fd = native_hidden_exe(im, err, sizeof err);
  if (fd < 0) die(err);
  int n = 0;
  while (args[n]) n++;
  char **argv = calloc((size_t)n + 2, sizeof *argv);
  argv[0] = "huz";
  memcpy(argv + 1, args, (size_t)n * sizeof *argv);
  fflush(NULL);
  fexecve(fd, argv, environ);
  fprintf(stderr, "huz: cannot start the program: %s%s\n", strerror(errno),
          errno == ENOENT ? " (it calls functions of other libraries, which needs glibc)" : "");
  exit(1);
}

// Starts it once for one test. True if the test passed; otherwise what the program said about it is in `said`.
static bool test_outside(const NativeImage *im, Bytes *said) {
  char err[2048], path[32];
  const int fd = native_hidden_exe(im, err, sizeof err);
  if (fd < 0) die(err);
  int pipe_[2];
  if (pipe2(pipe_, O_CLOEXEC)) die("cannot start the tests");
  const pid_t child = fork();
  if (!child) {
    dup2(pipe_[1], 2);
    char *argv[] = {"huz", NULL};
    fexecve(fd, argv, environ);
    dprintf(2, "huz: cannot start the program: %s\n", strerror(errno));
    _exit(1);
  }
  close(pipe_[1]), close(fd);
  said->n = 0;
  for (ssize_t k = 1; k > 0;) {
    if (said->cap - said->n < 4096) said->p = realloc(said->p, said->cap = said->cap * 2 + 8192);
    k = read(pipe_[0], said->p + said->n, said->cap - said->n - 1);
    if (k > 0) said->n += (size_t)k;
    if (k < 0 && errno == EINTR) k = 1;
  }
  close(pipe_[0]);
  int status = 0;
  while (child > 0 && waitpid(child, &status, 0) < 0 && errno == EINTR) {
  }
  if (child > 0 && WIFSIGNALED(status)) {
    snprintf(path, sizeof path, "stopped by signal %d", WTERMSIG(status));
    said->n = strlen(path);
    memcpy(said->p, path, said->n);
  }
  said->p[said->n] = 0;
  return child > 0 && WIFEXITED(status) && !WEXITSTATUS(status);
}

static int tests_outside(NativeImage *im) {
  u32 pass = 0, fail = 0;
  const double t0 = now_ms();
  Bytes said = {0};
  for (u32 i = 0; i < g_ndecls; i++) {
    const Decl *d = g_decls[i];
    if (d->kind != D_TEST || d->m->lib) continue;
    im->entry = d->fn;
    if (test_outside(im, &said)) {
      fwrite(said.p, 1, said.n, stderr); // what C functions have to say
      pass++;
      continue;
    }
    fail++;
    // The last line is the one about the failure, as the runtime writes it.
    char *s = (char *)said.p, *last = s;
    while (said.n && s[said.n - 1] == '\n') s[--said.n] = 0;
    for (char *c = s; *c; c++)
      if (*c == '\n') last = c + 1;
    fwrite(s, 1, (size_t)(last - s), stderr);
    if (!strncmp(last, "huz: ", 5)) last += 5;
    fprintf(stderr, "FAIL %.*s\n     %s\n", (int)d->title_len, d->title, last);
  }
  fprintf(stderr, "%u passed, %u failed (%.1f ms)\n", pass, fail, now_ms() - t0);
  return fail ? 1 : 0;
}
