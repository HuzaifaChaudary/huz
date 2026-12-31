// e2e.c - whole programs through llvm_build: output, exit code and trap message of the executable
// against the interpreter in ref.h. Usage: e2e <folder for the executables> [only this program]
#include "build.h"
#include "../../src/backend.h"
#include "../../src/rt.c"
#include "ref.h"
#include <fcntl.h>
#include <mach-o/loader.h>
#include <spawn.h>
#include <sys/wait.h>

extern char **environ;
static Mb *mb;

static uint32_t text(Fn *f, const char *s) { // print a string
  uint32_t d = vreg(f, T_PTR);
  ins(f, IR_DATA, T_PTR, d, 0, mb_data(mb, s, strlen(s)), 0);
  rt0(f, RT_out_str, ARGS(d, iconst(f, T_I64, (int64_t)strlen(s))));
  return d;
}

static void show(Fn *f, uint32_t v) { // print a value and a space
  int ty = f->f.vty[v];
  rt0(f, ty == T_F64 ? RT_out_f64 : ty == T_BOOL ? RT_out_bool : ty_is_signed(ty) ? RT_out_int : RT_out_uint, &v, 1);
  rt0(f, RT_out_byte, ARGS(iconst(f, T_I64, ' ')));
}

static void newline(Fn *f) { rt0(f, RT_out_byte, ARGS(iconst(f, T_I64, '\n'))); }

static uint32_t var(Fn *f, int ty, int64_t v) { return iconst(f, ty, v); }

static void set(Fn *f, uint32_t d, uint32_t v) { ins(f, IR_MOV, f->f.vty[d], d, v, 0, 0); }

// for (i = from; i < n; i++) { ... }, bottom-tested like the front end writes it
typedef struct {
  uint32_t i, n, top, out;
} Loop;

static Loop loop(Fn *f, int64_t from, uint32_t n, int cold) {
  Loop l = {vreg(f, T_I64), n, label(f), label(f)};
  ins(f, IR_ICONST, T_I64, l.i, 0, (uint32_t)from, 0);
  jcc(f, T_I64, l.i, CC_GE, n, l.out);
  ins(f, IR_LOOP, 0, 0, (uint32_t)cold, 0, 0);
  place(f, l.top);
  return l;
}

static void loop_end(Fn *f, Loop l) {
  flag(ins(f, IR_ADD, T_I64, l.i, l.i, 1, 0), F_IMM | F_SAFE);
  jcc(f, T_I64, l.i, CC_LT, l.n, l.top);
  ins(f, IR_ENDLOOP, 0, 0, 0, 0, 0);
  place(f, l.out);
}

// ---------------------------------------------------------------- the programs
static void p_hello(Fn *f) {
  text(f, "hello \"quoted\" \\ tab\t");
  show(f, var(f, T_I64, INT64_MIN));
  show(f, var(f, T_U64, -1));
  show(f, var(f, T_I32, -5));
  show(f, fconst(f, T_F64, 0.1));
  show(f, var(f, T_BOOL, 1));
  uint32_t s = fconst(f, T_F32, 0.1), d = vreg(f, T_F64);
  with_x(ins(f, IR_CAST, T_F64, d, s, 0, 0), T_F32);
  show(f, d);
  newline(f);
}

static void p_fib(Fn *f) {
  Fn *g = fn_new(mb, "fib", T_I64, -1);
  uint32_t n = param(g, T_I64), big = label(g), a = vreg(g, T_I64), b = vreg(g, T_I64), gi = fn_index(mb, g);
  jcci(g, T_I64, n, CC_GE, 2, big);
  ret1(g, n);
  place(g, big);
  uint32_t m = op2i(g, IR_SUB, T_I64, n, 1), k = op2i(g, IR_SUB, T_I64, n, 2);
  calls(g, IR_CALL, gi, &m, 1, &a, 1);
  calls(g, IR_CALL, gi, &k, 1, &b, 1);
  ret1(g, op2(g, IR_ADD, T_I64, a, b));
  uint32_t c = var(f, T_I64, 22), r = vreg(f, T_I64);
  calls(f, IR_CALL, gi, &c, 1, &r, 1);
  show(f, r);
  newline(f);
}

// Many arguments and results of every type, beyond what fits in registers.
static void p_many(Fn *f) {
  enum { NA = 36, NR = 13 };

  static const uint8_t AT[12] = {T_I64, T_F64, T_U8, T_F32, T_I32, T_BOOL, T_PTR, T_I16, T_F64, T_U32, T_I8, T_U16};
  Fn *g = calloc(1, sizeof *g);
  *g =
      *fn_new(mb, "many", T_I64, T_F64, T_BOOL, T_U8, T_F32, T_I32, T_PTR, T_U64, T_F64, T_I8, T_F64, T_F32, T_I64, -1);
  mb->m.funcs[mb->m.nfuncs - 1] = &g->f;
  g->f.flags = FN_NOINLINE;
  uint32_t p[NA], gi = fn_index(mb, g);
  for (int i = 0; i < NA; i++) p[i] = param(g, AT[i % 12]);
  uint32_t sum = var(g, T_I64, 0), fs = fconst(g, T_F64, 0);
  for (int i = 0; i < NA; i++) {
    int ty = AT[i % 12];
    uint32_t w;
    if (ty_is_float(ty)) {
      w = p[i];
      if (ty == T_F32) with_x(ins(g, IR_CAST, T_F64, w = vreg(g, T_F64), p[i], 0, 0), T_F32);
      ins(g, IR_FADD, T_F64, fs, op2(g, IR_FMUL, T_F64, fs, fconst(g, T_F64, 1.5)), w, 0);
    } else {
      w = bits(g, T_I64, ty, p[i]);
      uint32_t k = op2i(g, IR_MULW, T_I64, sum, 31);
      ins(g, IR_ADDW, T_I64, sum, k, w, 0);
    }
  }
  uint32_t r[NR];
  for (int i = 0; i < NR; i++) {
    int ty = g->f.rets[i];
    r[i] = ty == T_F64   ? op2(g, IR_FADD, T_F64, fs, fconst(g, T_F64, i))
           : ty == T_F32 ? p[3 + 12 * (i % 3)]
                         : bits(g, ty, T_I64, op2i(g, IR_ADDW, T_I64, sum, i));
  }
  done(g, r, NR);
  for (int round = 0; round < 2; round++) {
    uint32_t a[NA], res[NR];
    for (int i = 0; i < NA; i++) {
      int ty = AT[i % 12];
      a[i] = ty_is_float(ty) ? fconst(f, ty, i * 1.25 - round)
                             : iconst(f, ty, ty == T_BOOL ? i / 12 & 1 : (i * 37 + round) % 100);
    }
    for (int i = 0; i < NR; i++) res[i] = vreg(f, g->f.rets[i]);
    calls(f, IR_CALL, gi, a, NA, res, NR);
    for (int i = 0; i < NR; i++) {
      int ty = g->f.rets[i];
      uint32_t v = res[i];
      if (ty == T_F32) with_x(ins(f, IR_CAST, T_F64, v = vreg(f, T_F64), res[i], 0, 0), T_F32);
      if (ty == T_PTR) v = bits(f, T_U64, T_PTR, v);
      show(f, v);
    }
    newline(f);
    uint32_t two[2] = {vreg(f, T_I64), vreg(f, T_F64)}; // take only the first results
    calls(f, IR_CALL, gi, a, NA, two, 2);
    show(f, two[0]), show(f, two[1]);
    newline(f);
  }
}

// Three lists that grow together, each with its own alias class, then a checked read back.
static void p_lists(Fn *f) {
  static const uint8_t ET[3] = {T_I64, T_U8, T_F64};
  uint32_t p[3], cap[3], n = var(f, T_I64, 5000), len = var(f, T_I64, 0);
  for (int k = 0; k < 3; k++) p[k] = iconst(f, T_PTR, 0), cap[k] = var(f, T_I64, 0);
  Loop l = loop(f, 0, n, 0);
  for (int k = 0; k < 3; k++) {
    with_x(ins(f, IR_GROW, 0, (uint32_t)ty_size(ET[k]), p[k], cap[k], len), k + 1);
    uint32_t v;
    if (ET[k] == T_F64)
      with_x(ins(f, IR_CAST, T_F64, v = vreg(f, T_F64), l.i, 0, 0), T_I64);
    else
      v = bits(f, ET[k], T_I64, op2i(f, IR_MULW, T_I64, l.i, 7));
    with_x(ins(f, IR_STX, ET[k], 0, p[k], len, v), k + 1);
  }
  flag(ins(f, IR_ADD, T_I64, len, len, 1, 0), F_IMM);
  loop_end(f, l);
  uint32_t sum = var(f, T_I64, 0), fs = fconst(f, T_F64, 0);
  l = loop(f, 0, len, 0);
  for (int k = 0; k < 3; k++) {
    ins(f, IR_BOUND, 0, 0, l.i, len, 0);
    uint32_t v = vreg(f, ET[k]);
    with_x(ins(f, IR_LDX, ET[k], v, p[k], l.i, 0), k + 1);
    if (ET[k] == T_F64)
      ins(f, IR_FADD, T_F64, fs, fs, v, 0);
    else
      ins(f, IR_ADD, T_I64, sum, sum, bits(f, T_I64, ET[k], v), 0);
  }
  loop_end(f, l);
  show(f, sum), show(f, fs), show(f, len), show(f, cap[0]), show(f, cap[1]);
  for (int k = 0; k < 3; k++) rt0(f, RT_free, ARGS(p[k], op2i(f, IR_MUL, T_I64, cap[k], ty_size(ET[k]))));
  newline(f);
}

static void p_trees(Fn *f) {
  Fn *mk = fn_new(mb, "make", T_PTR, -1), *ck = fn_new(mb, "check", T_I64, -1);
  uint32_t mi = fn_index(mb, mk), ci = fn_index(mb, ck);
  uint32_t d = param(mk, T_I64), leaf = label(mk), n = vreg(mk, T_PTR), a = vreg(mk, T_PTR), b = vreg(mk, T_PTR);
  ins(mk, IR_NEW, T_PTR, n, 0, 0, 16);
  jcci(mk, T_I64, d, CC_EQ, 0, leaf);
  uint32_t e = op2i(mk, IR_SUB, T_I64, d, 1);
  calls(mk, IR_CALL, mi, &e, 1, &a, 1);
  calls(mk, IR_CALL, mi, &e, 1, &b, 1);
  store_at(mk, T_PTR, n, 0, a), store_at(mk, T_PTR, n, 8, b);
  ret1(mk, n);
  place(mk, leaf);
  uint32_t nil = iconst(mk, T_PTR, 0);
  store_at(mk, T_PTR, n, 0, nil), store_at(mk, T_PTR, n, 8, nil);
  ret1(mk, n);
  n = param(ck, T_PTR), leaf = label(ck);
  a = load_at(ck, T_PTR, n, 0), b = load_at(ck, T_PTR, n, 8);
  ins(ck, IR_DEL, 0, 0, n, 0, 16);
  jcc(ck, T_PTR, a, CC_EQ, iconst(ck, T_PTR, 0), leaf);
  uint32_t x = vreg(ck, T_I64), y = vreg(ck, T_I64);
  calls(ck, IR_CALL, ci, &a, 1, &x, 1);
  calls(ck, IR_CALL, ci, &b, 1, &y, 1);
  ret1(ck, op2i(ck, IR_ADD, T_I64, op2(ck, IR_ADD, T_I64, x, y), 1));
  place(ck, leaf);
  ret1(ck, iconst(ck, T_I64, 1));
  Loop l = loop(f, 0, var(f, T_I64, 11), 0);
  uint32_t t = vreg(f, T_PTR), c = vreg(f, T_I64);
  calls(f, IR_CALL, mi, &l.i, 1, &t, 1);
  calls(f, IR_CALL, ci, &t, 1, &c, 1);
  show(f, c);
  loop_end(f, l);
  newline(f);
}

static void p_switch(Fn *f) { // a small state machine
  uint32_t s = var(f, T_I64, 0), acc = var(f, T_I64, 1), done_ = label(f), join = label(f), lab[6];
  Loop l = loop(f, 0, var(f, T_I64, 1000), 0);
  for (int i = 0; i < 6; i++) lab[i] = label(f);
  ins(f, IR_SWITCH, T_I64, 0, s, list(f, lab, 6), 6);
  for (int i = 0; i < 6; i++) {
    place(f, lab[i]);
    set(f, acc, op2i(f, IR_XOR, T_I64, op2i(f, IR_MULW, T_I64, acc, 2 * i + 3), i * 1000 + 7));
    set(f, s, op2i(f, IR_REM, T_I64, op2i(f, IR_ADD, T_I64, op2i(f, IR_AND, T_I64, acc, 255), i), 6));
    if (i < 5) jmp(f, join);
  }
  place(f, join);
  loop_end(f, l);
  place(f, done_);
  show(f, acc), show(f, s);
  newline(f);
}

static void p_sieve(Fn *f) {
  uint32_t n = var(f, T_I64, 20000), p = rt1(f, RT_zalloc, T_PTR, &n, 1), count = var(f, T_I64, 0),
           one = var(f, T_BOOL, 1);
  Loop l = loop(f, 2, n, 0);
  uint32_t v = vreg(f, T_BOOL), skip = label(f), top = label(f), out = label(f);
  ins(f, IR_BOUND, 0, 0, l.i, n, 0);
  with_x(ins(f, IR_LDX, T_BOOL, v, p, l.i, 0), 1);
  ins(f, IR_JNZ, T_BOOL, 0, v, 0, skip);
  flag(ins(f, IR_ADD, T_I64, count, count, 1, 0), F_IMM);
  uint32_t j = op2(f, IR_MUL, T_I64, l.i, l.i);
  jcc(f, T_I64, j, CC_GE, n, out);
  ins(f, IR_LOOP, 0, 0, 0, 0, 0);
  place(f, top);
  ins(f, IR_BOUND, 0, 0, j, n, 0);
  with_x(ins(f, IR_STX, T_BOOL, 0, p, j, one), 1);
  ins(f, IR_ADD, T_I64, j, j, l.i, 0);
  jcc(f, T_I64, j, CC_LT, n, top);
  ins(f, IR_ENDLOOP, 0, 0, 0, 0, 0);
  place(f, out);
  place(f, skip);
  loop_end(f, l);
  show(f, count);
  rt0(f, RT_free, ARGS(p, n));
  newline(f);
}

// A loop in two versions, picked by a test of its arithmetic up front: the fast copy has no checks.
static void versioned(Fn *f, uint32_t p, uint32_t len, uint32_t n) {
  uint32_t over = var(f, T_BOOL, 0), last = vreg(f, T_I64), slow = label(f), join = label(f), sum = var(f, T_I64, 0);
  flag(ins(f, IR_SUBF, T_I64, last, n, 1, over), F_IMM);
  uint32_t bad = vreg(f, T_BOOL);
  with_x(ins(f, IR_CMP, T_I64, bad, n, len, 0), CC_GT);
  ins(f, IR_OR, T_BOOL, bad, bad, over, 0);
  flag(ins(f, IR_JNZ, T_BOOL, 0, bad, 0, slow), F_UNLIKELY);
  for (int cold = 0; cold < 2; cold++) {
    Loop l = loop(f, 0, n, cold);
    if (cold) ins(f, IR_BOUND, 0, 0, l.i, len, 0);
    uint32_t v = vreg(f, T_I64);
    with_x(ins(f, IR_LDX, T_I64, v, p, l.i, 0), 1);
    flag(ins(f, IR_ADD, T_I64, sum, sum, v, 0), cold ? 0 : F_SAFE);
    loop_end(f, l);
    if (!cold) jmp(f, join), place(f, slow);
  }
  place(f, join);
  show(f, sum);
}

static void p_versions(Fn *f) {
  f->line = 77;
  uint32_t len = var(f, T_I64, 1000), p = rt1(f, RT_alloc, T_PTR, ARGS(iconst(f, T_I64, 8000)));
  Loop l = loop(f, 0, len, 0);
  with_x(ins(f, IR_STX, T_I64, 0, p, l.i, op2i(f, IR_MUL, T_I64, l.i, 3)), 1);
  loop_end(f, l);
  versioned(f, p, len, len);
  versioned(f, p, len, var(f, T_I64, 17));
  versioned(f, p, len, var(f, T_I64, 0));
  versioned(f, p, len, var(f, T_I64, -4));
  versioned(f, p, len, var(f, T_I64, 1001)); // traps in the checked copy
}

static void p_overflow(Fn *f) {
  text(f, "before the trap\n");
  f->line = 1u << 22 | 1234;
  uint32_t two[2] = {vreg(f, T_PTR), vreg(f, T_I64)};
  calls(f, IR_RT, RT_arg, ARGS(iconst(f, T_I64, 0)), two, 2);
  show(f, op2(f, IR_ADD, T_I64, iconst(f, T_I64, INT64_MAX - 2), two[1])); // the argument has 3 bytes
}

static void p_args(Fn *f) {
  uint32_t n = rt1(f, RT_arg_count, T_I64, NOARGS);
  Loop l = loop(f, 0, n, 0);
  uint32_t two[2] = {vreg(f, T_PTR), vreg(f, T_I64)};
  calls(f, IR_RT, RT_arg, &l.i, 1, two, 2);
  rt0(f, RT_out_str, two, 2);
  text(f, "|");
  loop_end(f, l);
  uint32_t five = iconst(f, T_I64, 5);
  calls(f, IR_RT, RT_arg, &five, 1, two, 2);
  show(f, two[1]);
}

static void p_check_fail(Fn *f) {
  text(f, "x");
  uint32_t d = vreg(f, T_PTR);
  ins(f, IR_DATA, T_PTR, d, 0, mb_data(mb, "check failed: a == b", 20), 0);
  rt0(f, RT_check_fail, ARGS(d, iconst(f, T_I64, 20), iconst(f, T_I64, 42)));
}

static void p_exit(Fn *f) {
  text(f, "leaving");
  rt0(f, RT_exit, ARGS(iconst(f, T_I64, 7)));
}

static void p_stack(Fn *f) { // endless recursion that is not a loop in disguise
  Fn *g = fn_new(mb, "deep", T_I64, -1);
  uint32_t n = param(g, T_I64), a = vreg(g, T_I64), b = vreg(g, T_I64), gi = fn_index(mb, g);
  uint32_t m = op2i(g, IR_ADDW, T_I64, n, 1), k = op2i(g, IR_MULW, T_I64, n, 3);
  calls(g, IR_CALL, gi, &m, 1, &a, 1);
  calls(g, IR_CALL, gi, &k, 1, &b, 1);
  ret1(g, op2(g, IR_XOR, T_I64, a, op2i(g, IR_MULW, T_I64, b, 5)));
  uint32_t r = vreg(f, T_I64);
  text(f, "going down\n");
  calls(f, IR_CALL, gi, ARGS(iconst(f, T_I64, 1)), &r, 1);
  show(f, r);
}

static void p_math(Fn *f) {
  Loop l = loop(f, 1, var(f, T_I64, 6), 0);
  uint32_t x = vreg(f, T_F64), y;
  with_x(ins(f, IR_CAST, T_F64, x, l.i, 0, 0), T_I64);
  static const uint8_t ONE[] = {RT_sin, RT_cos, RT_tan, RT_exp, RT_log};
  for (int i = 0; i < 5; i++) show(f, rt1(f, ONE[i], T_F64, &x, 1));
  y = op2(f, IR_FDIV, T_F64, x, fconst(f, T_F64, 7));
  show(f, rt1(f, RT_pow, T_F64, ARGS(x, y)));
  show(f, rt1(f, RT_atan2, T_F64, ARGS(x, y)));
  show(f, rt1(f, RT_fmod, T_F64, ARGS(x, y)));
  show(f, op2(f, IR_FSQRT, T_F64, x, 0));
  newline(f);
  loop_end(f, l);
  uint32_t a = vreg(f, T_PTR), nil = iconst(f, T_PTR, 0), d = vreg(f, T_BOOL);
  ins(f, IR_FNADDR, T_PTR, a, 1, 0, 0); // function 1: see odd_names
  with_x(ins(f, IR_CMP, T_PTR, d, a, nil, 0), CC_NE);
  show(f, d);
}

static void p_names(Fn *f) { // names that need quoting, and names of C library functions
  static const char *const N[] = {"main",      "memcpy", "List<i64>.push", "a \"b\" \\ c", "\xc3\xa9t\xc3\xa9",
                                  "huz_alloc", "printf", "x#2,y"};
  uint32_t acc = var(f, T_I64, 5);
  for (int i = 0; i < 8; i++) {
    Fn *g = fn_new(mb, N[i], T_I64, -1);
    g->f.flags = i & 1 ? FN_NOINLINE : i & 2 ? FN_COLD : FN_INLINE;
    uint32_t p = param(g, T_I64);
    ret1(g, op2i(g, IR_ADD, T_I64, op2i(g, IR_MUL, T_I64, p, 3), i));
    calls(f, IR_CALL, fn_index(mb, g), &acc, 1, &acc, 1);
  }
  show(f, acc);
}

// A pure function that traps: neither sharing, moving nor dropping its calls may show. how: 0 = the
// same call in every round of a loop that prints, 1 = the result is not used, 2 = before the output.
static void order(Fn *f, int how) {
  Fn *g = fn_new(mb, "pure", T_I64, -1);
  g->f.flags = FN_NOINLINE;
  g->line = 9;
  uint32_t x = param(g, T_I64);
  ret1(g, op2(g, IR_DIV, T_I64, iconst(g, T_I64, 10), x));
  uint32_t zero = op2i(f, IR_SUB, T_I64, rt1(f, RT_arg_count, T_I64, NOARGS), 3), r = vreg(f, T_I64),
           gi = fn_index(mb, g);
  if (how == 0) {
    Loop l = loop(f, 0, var(f, T_I64, 4), 0);
    text(f, "round\n");
    calls(f, IR_CALL, gi, &zero, 1, &r, 1);
    show(f, op2(f, IR_ADD, T_I64, r, l.i));
    loop_end(f, l);
  } else {
    if (how == 1) text(f, "first\n");
    calls(f, IR_CALL, gi, &zero, 1, &r, 1);
    text(f, "never\n");
  }
}

static void p_order0(Fn *f) { order(f, 0); }

static void p_order1(Fn *f) { order(f, 1); }

static void p_order2(Fn *f) { order(f, 2); }

// Recursion of several shapes: Ackermann, a tail call, one inside a loop, one with an effect, and one
// that overflows deep down.
static void p_recursion(Fn *f) {
  Fn *a = fn_new(mb, "ack", T_I64, -1), *t = fn_new(mb, "gcd", T_I64, -1), *q = fn_new(mb, "queens", T_I64, -1),
     *h = fn_new(mb, "hanoi", T_I64, -1), *d = fn_new(mb, "power", T_I64, -1);
  uint32_t r = vreg(f, T_I64);
  {
    uint32_t m = param(a, T_I64), n = param(a, T_I64), l1 = label(a), l2 = label(a), v = vreg(a, T_I64),
             i = fn_index(mb, a);
    jcci(a, T_I64, m, CC_NE, 0, l1);
    ret1(a, op2i(a, IR_ADD, T_I64, n, 1));
    place(a, l1);
    uint32_t m1 = op2i(a, IR_SUB, T_I64, m, 1);
    jcci(a, T_I64, n, CC_NE, 0, l2);
    calls(a, IR_CALL, i, ARGS(m1, iconst(a, T_I64, 1)), &v, 1);
    ret1(a, v);
    place(a, l2);
    calls(a, IR_CALL, i, ARGS(m, op2i(a, IR_SUB, T_I64, n, 1)), &v, 1);
    calls(a, IR_CALL, i, ARGS(m1, v), &v, 1);
    ret1(a, v);
    calls(f, IR_CALL, i, ARGS(iconst(f, T_I64, 2), iconst(f, T_I64, 9)), &r, 1), show(f, r);
  }
  {
    uint32_t x = param(t, T_I64), y = param(t, T_I64), l = label(t), v = vreg(t, T_I64), i = fn_index(mb, t);
    jcci(t, T_I64, y, CC_NE, 0, l);
    ret1(t, x);
    place(t, l);
    calls(t, IR_CALL, i, ARGS(y, op2(t, IR_REM, T_I64, x, y)), &v, 1);
    ret1(t, v);
    calls(f, IR_CALL, i, ARGS(iconst(f, T_I64, 1071 * 1029), iconst(f, T_I64, 462 * 1029)), &r, 1), show(f, r);
  }
  {
    uint32_t left = param(q, T_I64), cols = param(q, T_I64), dl = param(q, T_I64), dr = param(q, T_I64), go = label(q),
             i = fn_index(mb, q);
    jcci(q, T_I64, left, CC_NE, 0, go);
    ret1(q, iconst(q, T_I64, 1));
    place(q, go);
    uint32_t sum = iconst(q, T_I64, 0), one = iconst(q, T_I64, 1), v = vreg(q, T_I64);
    Loop l = loop(q, 0, iconst(q, T_I64, 6), 0);
    uint32_t bit = safe2(q, IR_SHL, T_I64, one, l.i), skip = label(q);
    uint32_t taken = op2(q, IR_AND, T_I64, op2(q, IR_OR, T_I64, op2(q, IR_OR, T_I64, cols, dl), dr), bit);
    jcci(q, T_I64, taken, CC_NE, 0, skip);
    calls(q, IR_CALL, i,
          ARGS(op2i(q, IR_SUB, T_I64, left, 1), op2(q, IR_OR, T_I64, cols, bit),
               safe2i(q, IR_SHL, T_I64, op2(q, IR_OR, T_I64, dl, bit), 1),
               safe2i(q, IR_SHR, T_I64, op2(q, IR_OR, T_I64, dr, bit), 1)),
          &v, 1);
    ins(q, IR_ADD, T_I64, sum, sum, v, 0);
    place(q, skip);
    loop_end(q, l);
    ret1(q, sum);
    calls(f, IR_CALL, i, ARGS(iconst(f, T_I64, 6), iconst(f, T_I64, 0), iconst(f, T_I64, 0), iconst(f, T_I64, 0)), &r,
          1),
        show(f, r);
  }
  {
    uint32_t n = param(h, T_I64), x = param(h, T_I64), y = param(h, T_I64), go = label(h), v = vreg(h, T_I64),
             w = vreg(h, T_I64), i = fn_index(mb, h);
    jcci(h, T_I64, n, CC_NE, 0, go);
    ret1(h, n);
    place(h, go);
    uint32_t m = op2i(h, IR_SUB, T_I64, n, 1),
             z = op2(h, IR_SUB, T_I64, op2i(h, IR_XOR, T_I64, op2(h, IR_ADD, T_I64, x, y), 0), iconst(h, T_I64, 0));
    z = op2(h, IR_SUB, T_I64, iconst(h, T_I64, 6), z);
    calls(h, IR_CALL, i, ARGS(m, x, z), &v, 1);
    rt0(h, RT_out_int, ARGS(op2(h, IR_ADD, T_I64, op2i(h, IR_MUL, T_I64, x, 10), y)));
    calls(h, IR_CALL, i, ARGS(m, z, y), &w, 1);
    ret1(h, op2i(h, IR_ADD, T_I64, op2(h, IR_ADD, T_I64, v, w), 1));
    calls(f, IR_CALL, i, ARGS(iconst(f, T_I64, 5), iconst(f, T_I64, 1), iconst(f, T_I64, 3)), &r, 1), show(f, r);
  }
  {
    uint32_t n = param(d, T_I64), go = label(d), v = vreg(d, T_I64), w = vreg(d, T_I64), i = fn_index(mb, d);
    d->line = 55;
    jcci(d, T_I64, n, CC_NE, 0, go);
    ret1(d, iconst(d, T_I64, 2));
    place(d, go);
    uint32_t m = op2i(d, IR_SUB, T_I64, n, 1);
    calls(d, IR_CALL, i, &m, 1, &v, 1);
    calls(d, IR_CALL, i, &m, 1, &w, 1);
    ret1(d, op2(d, IR_MUL, T_I64, v, w));
    calls(f, IR_CALL, i, ARGS(iconst(f, T_I64, 5)), &r, 1), show(f, r);
    calls(f, IR_CALL, i, ARGS(iconst(f, T_I64, 6)), &r, 1), show(f, r);
  }
}

// Several hundred functions that call each other, enough to be worth splitting.
static void p_large(Fn *f) {
  enum { N = 300 };

  Fn *g[N];
  for (int i = 0; i < N; i++) {
    char name[32];
    snprintf(name, sizeof name, "work%d", i);
    g[i] = fn_new(mb, name, T_I64, T_F64, -1);
  }
  uint32_t base = fn_index(mb, g[0]);
  for (int i = 0; i < N; i++) {
    Fn *h = g[i];
    uint32_t x = param(h, T_I64), y = param(h, T_F64), s = var(h, T_I64, i);
    h->line = (uint32_t)i;
    if (i % 7 == 3) h->f.flags = FN_COLD;
    Loop l = loop(h, 0, op2i(h, IR_AND, T_I64, x, 7), 0);
    for (int k = 0; k < i % 20; k++)
      set(h, s, op2i(h, IR_XOR, T_I64, op2(h, IR_ADDW, T_I64, op2i(h, IR_MULW, T_I64, s, 2 * k + 3), l.i), k));
    loop_end(h, l);
    uint32_t r[2] = {vreg(h, T_I64), vreg(h, T_F64)};
    for (int k = 2 * i + 1; k <= 2 * i + 2 && k < N; k++) {
      calls(h, IR_CALL, base + (uint32_t)k,
            ARGS(op2i(h, IR_ADDW, T_I64, x, k), op2(h, IR_FMUL, T_F64, y, fconst(h, T_F64, 0.5))), r, 2);
      set(h, s, op2(h, IR_XOR, T_I64, op2i(h, IR_MULW, T_I64, s, 5), r[0]));
      ins(h, IR_FADD, T_F64, y, y, r[1], 0);
    }
    done(h, ARGS(s, y));
  }
  uint32_t r[2] = {vreg(f, T_I64), vreg(f, T_F64)};
  calls(f, IR_CALL, base, ARGS(iconst(f, T_I64, 3), fconst(f, T_F64, 1.75)), r, 2);
  show(f, r[0]), show(f, r[1]);
}

#define OK(n) {#n, p_##n, 0, NULL}

static const struct {
  const char *name;
  void (*make)(Fn *);
  int code;
  const char *err;
} PROGS[] = {
    OK(hello),
    OK(fib),
    OK(many),
    OK(lists),
    OK(trees),
    OK(switch),
    OK(sieve),
    OK(versions),
    OK(overflow),
    OK(args),
    OK(math),
    OK(names),
    OK(large),
    OK(order0),
    OK(order1),
    OK(order2),
    OK(recursion),
    {"check", p_check_fail, 101, "huz: check failed: a == b at test.huz:42\n"},
    {"exit", p_exit, 7, ""},
    {"stack", p_stack, 101, "huz: stack overflow or invalid memory access\n"},
};

enum { NPROG = sizeof PROGS / sizeof *PROGS };

static size_t slurp_fd(int fd, char *b, size_t cap) {
  size_t n = 0;
  for (ssize_t k; n < cap && (k = read(fd, b + n, cap - n)) > 0;) n += (size_t)k;
  close(fd);
  return n;
}

uint8_t g_build_id[16];

static char *file_bytes(const char *path, size_t *n) {
  int fd = open(path, O_RDONLY);
  struct stat st = {0};
  if (fd >= 0) fstat(fd, &st);
  char *b = malloc((size_t)st.st_size + 1);
  *n = fd < 0 ? 0 : slurp_fd(fd, b, (size_t)st.st_size + 1); // closes fd
  return b;
}

// Does the executable carry g_build_id as its LC_UUID, and end with its signature?
static bool has_id(const char *path) {
  size_t n;
  char *b = file_bytes(path, &n), *c = b + sizeof(struct mach_header_64);
  bool id = false, end = false;
  for (uint32_t i = 0; n > sizeof(struct mach_header_64) && i < ((struct mach_header_64 *)(void *)b)->ncmds; i++) {
    struct load_command *lc = (void *)c;
    if (lc->cmd == LC_UUID) id = !memcmp(((struct uuid_command *)(void *)c)->uuid, g_build_id, 16);
    if (lc->cmd == LC_CODE_SIGNATURE)
      end = ((struct linkedit_data_command *)(void *)c)->dataoff +
                ((struct linkedit_data_command *)(void *)c)->datasize ==
            n;
    c += lc->cmdsize;
  }
  free(b);
  return id && end;
}

// The same executable whatever the number of jobs, and with objects from the cache?
static bool repeatable(const char *folder, const char *path, const char *name) {
  static const struct {
    const char *jobs;
    bool cache;
  } WAYS[] = {{"1", false}, {"3", false}, {"2", true}, {"3", true}};

  char dir[1000], other[1000], err[1000] = "";
  snprintf(dir, sizeof dir, "%s/cache", folder);
  snprintf(other, sizeof other, "%s/again/%s", folder, name); // same name: it is part of the signature
  mkdir(dir, 0700);
  snprintf(err, sizeof err, "%s/again", folder), mkdir(err, 0700);
  size_t n, k;
  char *want = file_bytes(path, &n);
  bool ok = n > 0;
  for (int i = 0; i < 4 && ok; i++) {
    setenv("HUZ_JOBS", WAYS[i].jobs, 1), setenv("HUZ_CACHE", WAYS[i].cache ? dir : "", 1);
    ok = llvm_build(&mb->m, other, NULL, err, sizeof err);
    char *got = file_bytes(other, &k);
    ok = ok && k == n && !memcmp(got, want, n);
    if (!ok)
      printf("FAIL %s: another executable with %s jobs%s\n", name, WAYS[i].jobs, WAYS[i].cache ? " and a cache" : "");
    free(got);
  }
  unsetenv("HUZ_JOBS"), setenv("HUZ_CACHE", "", 1);
  unlink(other), free(want);
  return ok;
}

int main(int argc, char **argv) {
  static char *ARG[] = {NULL, "abc", "", "two words", NULL}; // arguments for every program
  huz_rt_init(3, ARG + 1, "");
  static jmp_buf jb;
  int bad = 0, ran = 0;
  static const char *const WAYS[][2] = {{"", ""}, {"HUZ_LLVM_LD", "1"}, {"HUZ_LLVM_PARTS", "3"}};
  double t[3] = {0};
  setenv("HUZ_CACHE", "", 1);
  for (int i = 0; i < NPROG; i++) {
    if (argc > 2 && strcmp(argv[2], PROGS[i].name)) continue;
    mb = mb_new();
    Fn *f = fn_new(mb, "start", -1);
    Fn *odd = fn_new(mb, "address taken", T_I64, -1); // function 1
    param(odd, T_F64);
    ret1(odd, param(odd, T_I64));
    PROGS[i].make(f);
    done(f, NOARGS);

    if (argc > 4 && !strcmp(argv[3], "time")) { // e2e <folder> <program> time <rounds>
      int rounds = atoi(argv[4]);
      for (int o = 3; o >= 1; o--) {
        double best = 1e9, sum = 0;
        for (int k = 0; k < rounds; k++) {
          char path[1000], err[1000] = "";
          snprintf(path, sizeof path, "%s/%s", argv[1], PROGS[i].name);
          uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
          if (!llvm_build(&mb->m, path, &(LlvmOptions){.opt = o}, err, sizeof err)) return puts(err), 1;
          double ms = (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1e6;
          best = ms < best ? ms : best, sum += ms;
        }
        printf("%-9s -O%d best %.2f ms, mean %.2f ms\n", PROGS[i].name, o, best, sum / rounds);
      }
      continue;
    }

    // What it should do.
    static char want[1 << 16];
    char want_err[600] = "";
    size_t nwant;
    int code = PROGS[i].code;
    huz_ctx.files = (char *)mb->m.data;
    ref.trap = 0, ref.fuel = 1ull << 32, out_len = 0;
    if (PROGS[i].make == p_stack) {
      nwant = (size_t)snprintf(want, sizeof want, "going down\n");
    } else {
      huz_test_jmp = &jb;
      if (PROGS[i].make == p_exit)
        out_len = snprintf(out_buf, 100, "leaving");
      else if (!setjmp(jb) && !setjmp(ref.stop))
        ref_call(&mb->m, 0, NULL, NULL);
      huz_test_jmp = NULL;
      nwant = (size_t)out_len;
      memcpy(want, out_buf, nwant);
      out_len = 0;
    }
    if (ref.trap) {
      code = 101;
      snprintf(want_err, sizeof want_err, "huz: %s at %s:%u\n", TRAP_TEXT[ref.trap],
               ref.line >> 22 ? "lib.huz" : "test.huz", ref.line & 0x3fffff);
    } else if (PROGS[i].err) {
      strcpy(want_err, PROGS[i].err);
    }

    for (int k = 0; k < 16; k++) g_build_id[k] = (uint8_t)(i * 31 + k * 7 + 1);
    for (int way = 0; way < 3; way++) {
      if (*WAYS[way][0]) setenv(WAYS[way][0], WAYS[way][1], 1);
      char path[1000], err[1000] = "";
      snprintf(path, sizeof path, "%s/%s", argv[1], PROGS[i].name);
      uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
      bool ok = llvm_build(&mb->m, path, &(LlvmOptions){.verbose = argc > 3}, err, sizeof err);
      t[way] += (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1e6;
      if (ok && !has_id(path)) ok = false, strcpy(err, "the build id is not in the file");
      if (ok && way == 2 && !repeatable(argv[1], path, PROGS[i].name)) bad++;
      if (*WAYS[way][0]) unsetenv(WAYS[way][0]);
      static char got[1 << 16];
      char got_err[1000] = "";
      size_t n = 0;
      int status = 0;
      if (ok) {
        int o[2], e[2];
        pid_t pid;
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        if (pipe(o) || pipe(e)) abort();
        posix_spawn_file_actions_adddup2(&fa, o[1], 1), posix_spawn_file_actions_adddup2(&fa, e[1], 2);
        posix_spawn_file_actions_addclose(&fa, o[0]), posix_spawn_file_actions_addclose(&fa, e[0]);
        ARG[0] = path;
        ok = posix_spawn(&pid, path, &fa, NULL, ARG, environ) == 0;
        close(o[1]), close(e[1]);
        n = slurp_fd(o[0], got, sizeof got);
        got_err[slurp_fd(e[0], got_err, sizeof got_err - 1)] = 0;
        if (ok)
          waitpid(pid, &status, 0);
        else
          snprintf(err, sizeof err, "cannot start it");
      }
      ran++;
      bool same = ok && n == nwant && !memcmp(got, want, n) && !strcmp(got_err, want_err) && WIFEXITED(status) &&
                  WEXITSTATUS(status) == code;
      if (same) continue;
      bad++;
      printf("FAIL %s (way %d): %s\n  want %d \"%.*s\" \"%s\"\n  got  %#x \"%.*s\" \"%s\"\n", PROGS[i].name, way, err,
             code, (int)(nwant > 300 ? 300 : nwant), want, want_err, status, (int)(n > 300 ? 300 : n), got, got_err);
    }
  }
  printf("e2e: %d builds run, %d failures; build time in total: %.0f ms, with ld %.0f ms, in 3 parts %.0f ms\n", ran,
         bad, t[0], t[1], t[2]);
  return bad != 0;
}
