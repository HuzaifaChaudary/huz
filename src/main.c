// main.c - the huz command: compile on all cores, then run, write or test the program.
#include "lower.h"
#include "linker.h"
#include "sha256.h"
#include "target.h"
#include <fcntl.h>
#include <limits.h>
#include <sched.h>
#include <sys/stat.h>
#include <unistd.h>

#define HUZ_VERSION "0.2.0"
extern const unsigned char prelude_huz[];
extern const unsigned int prelude_huz_len;

// ---------------------------------------------------------------- messages
void diag_print(const Diag *d) {
  Module *m = d->file < g_nmods ? g_mods[d->file] : NULL;
  bool color = isatty(2);
  const char *red = color ? "\033[1;31m" : "", *bold = color ? "\033[1m" : "", *off = color ? "\033[0m" : "";
  if (!m || !d->line) {
    fprintf(stderr, "%serror:%s %s\n", red, off, d->msg);
    return;
  }
  fprintf(stderr, "%s%s:%u:%u:%s %serror:%s %s\n", bold, m->path, d->line, d->col, off, red, off, d->msg);
  const char *s = m->src;
  for (u32 i = 1; i < d->line && s; i++) {
    s = strchr(s, '\n');
    if (s) s++;
  }
  if (!s) return;
  const char *e = strchr(s, '\n');
  int n = (int)(e ? e - s : (long)strlen(s));
  if (n > 200) n = 200;
  fprintf(stderr, "%5u | %.*s\n      | ", d->line, n, s);
  for (u32 i = 1; i < d->col && i < 200; i++) fputc(' ', stderr);
  fprintf(stderr, "%s^%s\n", red, off);
}

static int by_place(const void *a, const void *b) {
  const Diag *x = a, *y = b;
  if (x->file != y->file) return x->file < y->file ? -1 : 1;
  if (x->line != y->line) return x->line < y->line ? -1 : 1;
  return x->col < y->col ? -1 : x->col > y->col;
}

static void report(Diags *d) {
  qsort(d->list.p, d->list.n, sizeof *d->list.p, by_place);
  u32 shown = 0;
  for (u32 i = 0; i < d->list.n; i++) {
    if (i && !by_place(&d->list.p[i], &d->list.p[i - 1])) continue; // the same place, e.g. in two instances
    if (shown++ == 20) {
      fprintf(stderr, "... and more\n");
      break;
    }
    diag_print(&d->list.p[i]);
  }
}

// ---------------------------------------------------------------- compiling all functions
typedef enum { M_CHECK, M_NATIVE, M_LLVM } BackEnd;

typedef struct {
  Lower *L, *small;
  Diags dg, quiet;
  pthread_t th;
  u32 index;
} Worker;

static Worker *g_workers;
static BackEnd g_backend;
static bool g_dump, g_other; // g_other: for another kind of processor than that of this computer
static CodeBuf *g_bufs;
static CodeFn *g_code; // by function index
static _Atomic u32 g_claimed, g_active;
#define MAX_FNS (1u << 24)
#define SPARE_NAMES (1u << 16) // room for the names of the files that the main file uses, in bytes of source

// The instant back end compiles small functions into their callers and asks for their code here. They are lowered once
// more for that, by another Lower, because the one of this thread still holds the caller.
enum { SMALL_BODY = 240 }; // bytes of source

static _Atomic(const IrFunc *) *g_small; // by function index; NULL = nobody has asked yet
static const IrFunc not_small;

static const IrFunc *small_fn(u32 buf, u32 fn) { // the result is shared by all threads, so nobody may change it
  const IrFunc *f = atomic_load_explicit(&g_small[fn], memory_order_acquire);
  if (!f) {
    Worker *w = &g_workers[buf];
    if (!w->small) w->small = lower_new(&w->quiet); // mistakes are reported where the function itself is compiled
    const FnInst *fi = fn_at(fn);
    if (fi->kind == FK_USER && fi->d->kind == D_FUN && (fi->d->inl || fi->d->end - fi->d->body <= SMALL_BODY))
      f = lower_fn(w->small, fn, true);
    if (!f) f = &not_small;
    atomic_store_explicit(&g_small[fn], f, memory_order_release);
  }
  return f == &not_small ? NULL : f;
}

static void compile_one(Worker *w, u32 i) {
  const IrFunc *kept = atomic_load_explicit(&g_small[i], memory_order_acquire); // a caller has asked for it before
  IrFunc *f = kept && kept != &not_small ? (IrFunc *)kept : lower_fn(w->L, i, g_backend == M_LLVM);
  if (!f) return;
  if (g_dump && g_backend != M_LLVM) ir_dump_func(f, stdout);
  if (g_backend == M_NATIVE)
    (g_other ? other_compile : native_compile)(&g_bufs[w->index], f, w->index, &g_code[i]);
  else if (g_backend == M_LLVM)
    fn_at(i)->ir = f;
}

static void *work(void *arg) {
  Worker *w = arg;
  for (;;) {
    u32 n = atomic_load(&g_nfns), i = atomic_load(&g_claimed);
    if (i < n) { // take a few at a time, fewer near the end
      u32 k = (n - i) / 64 + 1;
      if (k > 32) k = 32;
      atomic_fetch_add(&g_active, 1);
      if (atomic_compare_exchange_strong(&g_claimed, &i, i + k))
        for (u32 j = i; j < i + k; j++) compile_one(w, j);
      atomic_fetch_sub(&g_active, 1);
      continue;
    }
    if (atomic_load(&g_active) == 0 && atomic_load(&g_claimed) >= atomic_load(&g_nfns)) return NULL;
    sched_yield();
  }
}

static u32 cores(void) {
  const char *e = getenv("HUZ_JOBS");
  u32 n = e && atoi(e) > 0 ? (u32)atoi(e) : os_cores();
  return n > 64 ? 64 : n;
}

static u32 compile_all(Worker *w0, u64 source_bytes) { // returns the number of threads used
  u32 n = 1;
  u64 others = 0;
  for (u32 k = 1; k < g_nmods; k++) others += g_mods[k]->len;
  syms_share(g_mods[0]->len + (others > SPARE_NAMES ? others : SPARE_NAMES));
  if (source_bytes > 48 << 10) n = cores();
  if (g_dump) n = 1;
  g_bufs = calloc(n, sizeof *g_bufs);
  g_code = os_pages(MAX_FNS * sizeof *g_code);
  g_small = os_pages(MAX_FNS * sizeof *g_small);
  if (g_backend == M_NATIVE && ON(inline)) native_callee = small_fn;
  Worker *ws = g_workers = calloc(n, sizeof *ws);
  ws[0].L = w0->L;
  for (u32 i = 1; i < n; i++) {
    ws[i].index = i;
    ws[i].L = lower_new(&ws[i].dg);
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 64 << 20);
    pthread_create(&ws[i].th, &at, work, &ws[i]);
  }
  work(&ws[0]);
  for (u32 i = 1; i < n; i++) {
    pthread_join(ws[i].th, NULL);
    for (u32 k = 0; k < ws[i].dg.list.n; k++) vec_push(&w0->dg.list, ws[i].dg.list.p[k]);
  }
  return n;
}

// ---------------------------------------------------------------- nothing to do?
uint8_t g_build_id[16];
extern char **environ;

// Everything that decides what the executable looks like: this compiler, the options, clang, the sources.
static void hash_inputs(bool optimise, bool portable) {
  Sha c;
  sha_start(&c);
#define ADD(p, n) sha_add(&c, p, n)
  uint8_t id[16];
  if (!os_own_id(id)) return; // cannot tell compilers apart, so always build
  ADD(id, 16);
  ADD(((char[]){optimise, portable}), 2);
  if (target_is_named()) ADD(g_target->name, strlen(g_target->name));
  ADD(&g_off, sizeof g_off);
  if (optimise) {
    u64 cpu = os_cpu(), clang = llvm_clang_id();
    ADD(&cpu, sizeof cpu);
    ADD(&clang, sizeof clang);
    for (char **e = environ; *e; e++) // settings of the optimiser
      if (!strncmp(*e, "HUZ_", 4) && strncmp(*e, "HUZ_JOBS=", 9) && strncmp(*e, "HUZ_CACHE=", 10))
        ADD(*e, strlen(*e) + 1);
  }
  for (u32 k = 0; k < g_nmods; k++) {
    Module *m = g_mods[k];
    u32 n[2] = {(u32)strlen(m->path), m->lib ? 0 : m->len}; // the library is a part of this compiler
    ADD(n, sizeof n);
    ADD(m->path, n[0]); // messages at run time name the file
    ADD(m->src, n[1]);
  }
#undef ADD
  uint8_t h[32];
  sha_end(&c, h);
  memcpy(g_build_id, h, 16);
  g_build_id[6] = (uint8_t)((g_build_id[6] & 0x0f) | 0x50); // the form of a UUID made from a hash
  g_build_id[8] = (uint8_t)((g_build_id[8] & 0x3f) | 0x80);
}

// `huz check` and `huz test` remember what has passed. Each has a file with 256 places for the hash of
// all inputs, of which the first byte says the place. Tests count only if they saw nothing outside.
typedef struct {
  uint8_t id[16];
  u32 tests;
} Passed;

static int g_passed = -1;

static bool passed_before(const char *name, u32 *tests) {
  char path[PATH_MAX];
  Passed p;
  if (!g_build_id[6] || !cache_folder(path, sizeof path - 16)) return false;
  strcat(strcat(path, "/"), name);
  g_passed = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (g_passed < 0 || !os_read_at(g_passed, &p, sizeof p, sizeof p * g_build_id[0]) || memcmp(p.id, g_build_id, 16))
    return false;
  *tests = p.tests;
  return true;
}

static void passed_now(u32 tests) {
  Passed p = {.tests = tests};
  memcpy(p.id, g_build_id, 16);
  if (g_passed >= 0) os_write_at(g_passed, &p, sizeof p, sizeof p * g_build_id[0]);
}

// ---------------------------------------------------------------- command line
static NORETURN void usage(int code) {
  FILE *f = code ? stderr : stdout;
  fprintf(f,
          "huz " HUZ_VERSION "\n"
          "\n"
          "  huz run FILE [ARGS...]       compile in memory and run\n"
          "  huz build FILE [-o OUT]      write an executable in milliseconds\n"
          "  huz build -O FILE [-o OUT]   write a fully optimised executable (LLVM)\n"
          "  huz build --target NAME FILE [-o OUT]   the same for another system\n"
          "  huz targets                  the systems that huz builds programs for\n"
          "  huz check FILE               report mistakes only\n"
          "  huz test FILE                run the tests in FILE and in the files it uses\n"
          "\n"
          "  --time          show where the time goes\n"
          "  --portable      with -O: run on %s, not only on this model\n"
          "  --emit-ir       show the intermediate code\n"
          "  --emit-ll FILE  with -O: also write the LLVM code\n"
          "  HUZ_JOBS=N      use N threads\n"
          "  HUZ_CACHE=DIR   where to remember results; empty for nowhere (" CACHE_FOLDER ")\n",
          g_target->runs_on);
  exit(code);
}

static NORETURN void die(const char *msg) {
  fprintf(stderr, "huz: %s\n", msg);
  exit(1);
}

static int run_tests(NativeCode *code) {
  u32 pass = 0, fail = 0;
  double t0 = now_ms();
  for (u32 i = 0; i < g_ndecls; i++) {
    Decl *d = g_decls[i];
    if (d->kind != D_TEST || d->m->lib) continue;
    jmp_buf jb;
    huz_test_jmp = &jb;
    volatile u32 at = i;
    if (setjmp(jb) == 0) {
      native_call(code, d->fn);
      pass++;
    } else {
      d = g_decls[at];
      huz_rt_flush();
      fprintf(stderr, "FAIL %.*s\n     %s\n", (int)d->title_len, d->title, huz_test_message);
      fail++;
    }
    i = at;
  }
  huz_test_jmp = NULL;
  huz_rt_flush();
#ifndef HUZ_RT_DEBUG // which still has to look for memory that was not given back
  if (!fail && !huz_outside) passed_now(pass);
#endif
  fprintf(stderr, "%u passed, %u failed (%.1f ms)\n", pass, fail, now_ms() - t0);
  return fail ? 1 : 0;
}

uint32_t g_off;

static void read_switches(void) { // llvm.c complains about unknown names
  static const char *const NAMES[] = {
#define X(name) #name,
      FRONT_SWITCHES(X)
#undef X
  };
  for (const char *s = getenv("HUZ_NO"); s && *s;) {
    size_t n = strcspn(s, ",");
    bool all = n == 3 && !memcmp(s, "all", 3);
    for (uint32_t k = 0; k < OFF_COUNT; k++)
      if (all || (strlen(NAMES[k]) == n && !memcmp(NAMES[k], s, n))) g_off |= 1u << k;
    s += n + (s[n] == ',');
  }
}

int main(int argc, char **argv) {
  os_start();
  double t0 = now_ms();
  read_switches();
  if (argc < 2) usage(1);
  const char *cmd = argv[1], *file = NULL, *out = NULL, *ll = NULL;
  int i = 2;
  bool optimise = false, timing = false, verbose = false, portable = false;
  if (!strcmp(cmd, "--help") || !strcmp(cmd, "-h") || !strcmp(cmd, "help")) usage(0);
  if (!strcmp(cmd, "--version") || !strcmp(cmd, "version")) {
    puts("huz " HUZ_VERSION);
    return 0;
  }
  if (!strcmp(cmd, "targets")) return target_list(), 0;
  size_t cl = strlen(cmd);
  if (cl > 4 && !strcmp(cmd + cl - 4, ".huz")) {
    cmd = "run";
    i = 1;
  }
  bool run = !strcmp(cmd, "run"), build = !strcmp(cmd, "build"), check = !strcmp(cmd, "check"),
       test = !strcmp(cmd, "test");
  if (!run && !build && !check && !test) {
    fprintf(stderr, "huz: there is no command %s\n\n", cmd);
    usage(1);
  }
  for (; i < argc; i++) {
    const char *a = argv[i];
    if (a[0] != '-') {
      if (file) die("only one file can be given; it names the others with 'use'");
      file = a;
      if (run) {
        i++;
        break;
      } // the rest belongs to the program
      continue;
    }
    if (!strcmp(a, "-O"))
      optimise = true;
    else if (!strcmp(a, "-o") && i + 1 < argc)
      out = argv[++i];
    else if (!strcmp(a, "--time"))
      timing = true;
    else if (!strcmp(a, "-v"))
      verbose = true;
    else if (!strcmp(a, "--portable"))
      portable = true;
    else if (!strcmp(a, "--target") && i + 1 < argc) {
      if (!target_choose(argv[++i])) {
        fprintf(stderr, "huz: there is no target %s; `huz targets` lists them\n", argv[i]);
        return 1;
      }
      portable = true;
    } else if (!strcmp(a, "--emit-ir"))
      g_dump = true;
    else if (!strcmp(a, "--emit-ll") && i + 1 < argc) {
      ll = argv[++i];
      optimise = true;
    } else {
      fprintf(stderr, "huz: unknown option %s\n\n", a);
      usage(1);
    }
  }
  if (!file) die("no file given");
  if (optimise && !build) die("-O goes with build");
  if (!target_runs_here() && (run || test))
    die("only programs for this system can be started here; use `huz build --target`");
  optimise |= build && !target_is_instant();
  char name[1024];
  if (build && !out) { // hello.huz -> hello, in the current folder
    const char *b = os_file_name(file);
    size_t n = strlen(b);
    if (n > 4 && !strcmp(b + n - 4, ".huz"))
      n -= 4;
    else
      die("name the output with -o");
    snprintf(name, sizeof name, "%.*s%s", (int)n, b, g_target->ending);
    out = name;
  }
  // Windows starts only programs with an ending by name.
  if (out && !strchr(os_file_name(out), '.') && strlen(out) + strlen(g_target->ending) < sizeof name)
    out = strcat(out == name ? name : strcpy(name, out), g_target->ending);
  g_backend = check ? M_CHECK : optimise ? M_LLVM : M_NATIVE;
  g_test_mode = test;
  g_check_only = check;
  g_optimise = g_backend == M_LLVM;
  g_other = !target_has_own_processor();

  // Load the main file first: the name table is sized by the amount of source.
  struct stat st;
  u64 size = stat(file, &st) == 0 ? (u64)st.st_size : 0;
  syms_init(size + SPARE_NAMES);
  types_init();
  names_init();
  Worker w0 = {0};
  w0.L = lower_new(&w0.dg);
  static jmp_buf jb;
  w0.dg.out = &jb;
  if (setjmp(jb)) {
    report(&w0.dg);
    return 1;
  }
  module_load(&w0.dg, file, sym_c("main"), NULL, 0, 0);
  if (!run && !ll && !g_dump && modules_follow()) {
    hash_inputs(optimise, portable);
    u32 tests = 0;
    if (build ? (target_is_named() ? link_is_current : exe_is_current)(out) : passed_before(check ? "checked" : "tested", &tests)) {
      if (test) fprintf(stderr, "%u passed, 0 failed (as before, nothing has changed)\n", tests);
      if (timing) fprintf(stderr, "unchanged %.2f ms\n", now_ms() - t0);
      return 0;
    }
  }
  g_prelude = module_text("prelude", (const char *)prelude_huz, prelude_huz_len);
  double t1 = now_ms();
  program_declare(w0.L, &w0.dg);
  if (w0.dg.list.n) {
    report(&w0.dg);
    return 1;
  }
  double t2 = now_ms();
  u64 bytes = 0;
  for (u32 k = 0; k < g_nmods; k++)
    if (!g_mods[k]->lib) bytes += g_mods[k]->len;
  u32 threads = compile_all(&w0, bytes);
  if (w0.dg.list.n) {
    report(&w0.dg);
    return 1;
  }
  double t3 = now_ms();
  IrFunc **fs = NULL;
  if (optimise) {
    const u32 n = atomic_load(&g_nfns);
    fs = malloc(n * sizeof *fs);
    for (u32 k = 0; k < n; k++) fs[k] = fn_at(k)->ir;
    if (ON(ranges)) find_safe_all(fs, n, 0);
    for (u32 k = 0; k < n && g_dump; k++)
      if (fs[k]) ir_dump_func(fs[k], stdout);
  }
  if (g_dump) return 0;

  data_add((char[16]){0}, 16, 1); // compiled code may read a little past the end of a text
  char err[2048] = "";
  int code = 0;
  NativeImage img = {.bufs = g_bufs,
                     .nbufs = threads,
                     .fns = g_code,
                     .nfns = atomic_load(&g_nfns),
                     .entry = 0,
                     .data = g_data,
                     .ndata = atomic_load(&g_ndata)};
  if (run || test) {
    NativeCode *c = native_load(&img, err, sizeof err);
    if (!c) die(err);
    double t4 = now_ms();
    if (timing)
      fprintf(stderr, "read %.2f ms, declare %.2f, compile %.2f (%u functions, %u threads), load %.2f\n", t1 - t0,
              t2 - t1, t3 - t2, img.nfns, threads, t4 - t3);
    huz_rt_init(argc - i, argv + i, (const char *)g_data);
    if (test)
      code = run_tests(c);
    else {
      native_call(c, 0);
      huz_rt_flush();
    }
#ifdef HUZ_RT_DEBUG
    if (!code) code = huz_rt_leaks();
#endif
  } else if (build) {
    if (optimise) {
      IrModule mod = {.funcs = fs, .nfuncs = img.nfns, .entry = 0, .data = g_data, .ndata = img.ndata};
      LlvmOptions o = {.portable = portable, .opt = 3, .emit_ll = ll, .verbose = verbose};
      if (!llvm_build(&mod, out, &o, err, sizeof err)) die(err);
    } else if (!(target_is_named() ? native_link_exe : native_write_exe)(&img, out, err, sizeof err))
      die(err);
    double t4 = now_ms();
    if (timing)
      fprintf(stderr, "read %.2f ms, declare %.2f, compile %.2f (%u functions, %u threads), write %.2f\n", t1 - t0,
              t2 - t1, t3 - t2, img.nfns, threads, t4 - t3);
  } else {
    if (timing)
      fprintf(stderr, "read %.2f ms, declare %.2f, check %.2f (%u functions, %u threads)\n", t1 - t0, t2 - t1, t3 - t2,
              img.nfns, threads);
    passed_now(0);
  }
  fflush(stdout);
  _exit(code); // the system takes the memory back faster than we could
}
